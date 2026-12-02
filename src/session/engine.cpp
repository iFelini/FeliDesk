#include "session/engine.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>

#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <chrono>
#include <fstream>
#include <set>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <thread>

extern char** environ;
#endif

#include <algorithm>

#include "core/log.h"

namespace fd {
namespace {

constexpr char kCodeAlphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
constexpr size_t kMaxViewers = 4;
constexpr uint64_t kResumeWindowMs = 180000;

std::string newCode() {
    std::string code;
    for (int i = 0; i < 6; ++i) code += kCodeAlphabet[crypto::randomBelow(sizeof kCodeAlphabet - 1)];
    return code;
}

#ifndef _WIN32
// The interfaces that have a way out to the Internet (a default route), for IPv4 and IPv6.
std::set<std::string> interfacesWithDefaultRoute() {
    std::set<std::string> names;
    std::ifstream v4("/proc/net/route");
    std::string line;
    std::getline(v4, line);  // the heading
    while (std::getline(v4, line)) {
        std::istringstream in(line);
        std::string name, destination;
        in >> name >> destination;
        if (destination == "00000000") names.insert(name);
    }
    std::ifstream v6("/proc/net/ipv6_route");
    while (std::getline(v6, line)) {
        std::istringstream in(line);
        std::string destination, destLen, source, sourceLen, nextHop, metric, refs, use, flags, name;
        in >> destination >> destLen >> source >> sourceLen >> nextHop >> metric >> refs >> use >> flags >> name;
        if (destination == "00000000000000000000000000000000" && destLen == "00") names.insert(name);
    }
    return names;
}

// IPv6 addresses the system made up for privacy and changes now and then (temporary): not an address to give out.
std::set<std::string> temporaryV6() {
    std::set<std::string> out;
    std::ifstream in("/proc/net/if_inet6");
    std::string address, index, prefix, scope, flags, name;
    while (in >> address >> index >> prefix >> scope >> flags >> name)
        if (std::stoi(flags, nullptr, 16) & 0x01) out.insert(address);  // IFA_F_TEMPORARY
    return out;
}

std::string v6Compact(const in6_addr& a) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 16; ++i) {
        s += digits[a.s6_addr[i] >> 4];
        s += digits[a.s6_addr[i] & 15];
    }
    return s;
}

// Addresses a friend could use to reach a server hosted on this computer.
std::vector<std::string> localAddresses() {
    std::vector<std::string> out, v6;
    const auto routed = interfacesWithDefaultRoute();
    const auto temporary = temporaryV6();
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (const ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK) || !routed.count(a->ifa_name)) continue;
        char text[INET6_ADDRSTRLEN] = "";
        if (a->ifa_addr->sa_family == AF_INET) {
            inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr, text, sizeof text);
            if (std::string(text).rfind("169.254.", 0) != 0) out.push_back(text);
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            const in6_addr& addr = reinterpret_cast<const sockaddr_in6*>(a->ifa_addr)->sin6_addr;
            if ((addr.s6_addr[0] & 0xE0) == 0x20 && !temporary.count(v6Compact(addr))) {  // global unicast only (2000::/3)
                inet_ntop(AF_INET6, &addr, text, sizeof text);
                v6.push_back("[" + std::string(text) + "]");
            }
        }
    }
    freeifaddrs(list);
    if (v6.size() > 1) v6.resize(1);
    out.insert(out.end(), v6.begin(), v6.end());
    return out;
}
#else
// Addresses a friend could use to reach a server hosted on this PC.
std::vector<std::string> localAddresses() {
    std::vector<std::string> out;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buffer(size);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
                        GAA_FLAG_INCLUDE_GATEWAYS;
    auto adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapters, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapters, &size);
    }
    if (r != NO_ERROR) return out;
    std::vector<std::string> v6;
    for (auto a = adapters; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstGatewayAddress)
            continue;
        for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
            char text[INET6_ADDRSTRLEN] = "";
            const sockaddr* sa = u->Address.lpSockaddr;
            if (sa->sa_family == AF_INET) {
                inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(sa)->sin_addr, text, sizeof text);
                if (std::string(text).rfind("169.254.", 0) != 0) out.push_back(text);
            } else if (sa->sa_family == AF_INET6 && u->SuffixOrigin != IpSuffixOriginRandom) {
                const in6_addr& addr = reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr;
                // global unicast only (2000::/3)
                if ((addr.u.Byte[0] & 0xE0) == 0x20) {
                    inet_ntop(AF_INET6, &addr, text, sizeof text);
                    v6.push_back("[" + std::string(text) + "]");
                }
            }
        }
    }
    if (v6.size() > 1) v6.resize(1);
    out.insert(out.end(), v6.begin(), v6.end());
    return out;
}
#endif

}  // namespace

void lockThisComputer() {
#ifdef _WIN32
    LockWorkStation();
#else
    // the session manager asks the desktop to lock the screen, whichever desktop it is
    pid_t pid = 0;
    char* argv[] = {const_cast<char*>("loginctl"), const_cast<char*>("lock-session"), nullptr};
    if (posix_spawnp(&pid, "loginctl", nullptr, nullptr, argv, environ) == 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) FD_WARN("the screen could not be locked (loginctl lock-session failed)");
    } else {
        FD_WARN("the screen could not be locked (loginctl cannot be started)");
    }
#endif
}

Engine::Engine(const fs::path& dataDirectory) {
    config_ = std::make_unique<Config>(dataDirectory);
    identity_ = crypto::Identity::loadOrCreate(dataDirectory / L"identity.bin");
    code_ = newCode();
}

Engine::~Engine() { shutdown(); }

void Engine::start() {
    executor_.post([this] {
        net::initNetworking();
        net::SignalingClient::Callbacks cb;
        cb.status = [this](net::ServerStatus status, const std::string& error) {
            {
                std::lock_guard lock(mutex_);
                network_.status = status;
                network_.error = error;
            }
            changed();
        };
        cb.relay = [this](const std::string& from, const Json& envelope) { onRelay(from, envelope); };
        cb.undeliverable = [this](const std::string& to) {
            for (auto& v : viewers())
                if (v->peerId() == to) v->undeliverable();
        };
        signaling_ = std::make_unique<net::SignalingClient>(executor_, identity_, std::move(cb));
        configureNetwork();
    });
}

void Engine::shutdown() {
    if (stopped_) return;
    setListener(nullptr);
    executor_.invoke([this] {
        if (host_ && !host_->ended()) host_->end("local", true);
        for (auto& v : viewers()) v->end("local");
    });
#ifdef _WIN32
    Sleep(350);  // allow goodbye messages to leave
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(350));  // allow goodbye messages to leave
#endif
    executor_.invoke([this] {
        stopped_ = true;
        {
            std::lock_guard lock(mutex_);
            host_.reset();
            viewers_.clear();
        }
        signaling_.reset();
        server_.reset();
    });
    stopped_ = true;
    executor_.stop();
}

void Engine::setListener(std::function<void()> listener) {
    std::lock_guard lock(mutex_);
    listener_ = std::move(listener);
}

void Engine::changed() {
    std::function<void()> listener;
    {
        std::lock_guard lock(mutex_);
        listener = listener_;
    }
    if (listener) listener();
}

std::string Engine::temporaryCode() {
    std::lock_guard lock(mutex_);
    return code_;
}

void Engine::renewCode() {
    {
        std::lock_guard lock(mutex_);
        code_ = newCode();
    }
    changed();
}

NetworkState Engine::network() const {
    std::lock_guard lock(mutex_);
    NetworkState s = network_;
    return s;
}

void Engine::applySettings() {
    executor_.post([this] {
        configureNetwork();
        changed();
    });
}

void Engine::configureNetwork() {
    if (!signaling_) return;
    Settings s = config_->settings();
    std::string url = s.serverUrl, key = s.serverKey;
    std::string wanted;
    if (s.hostServer) {
        if (s.serverKey.empty()) {
            // 128 random bits, written in a form that is easy to copy
            const Bytes random = crypto::randomBytes(16);
            config_->update([&](Settings& c) { c.serverKey = hexEncode(random.data(), random.size()); });
            s = config_->settings();
        }
        wanted = std::to_string(s.serverPort) + "|" + s.serverKey + "|" + (s.serverRelay ? "1" : "0") + "|" +
                 s.serverPublicAddress;
    }
    if (wanted != serverFingerprint_ || (s.hostServer && !server_)) {
        server_.reset();
        serverFingerprint_ = wanted;
        std::string error;
        if (s.hostServer) {
            try {
                net::ServerConfig config;
                config.port = static_cast<uint16_t>(s.serverPort);
                config.key = s.serverKey;
                config.relay = s.serverRelay;
                config.publicAddress = s.serverPublicAddress;
                server_ = std::make_unique<net::RendezvousServer>(config);
            } catch (const std::exception& e) {
                FD_ERROR("cannot start the embedded server: {}", e.what());
                error = e.what();
                serverFingerprint_.clear();
            }
        }
        std::lock_guard lock(mutex_);
        network_.hosting = server_ != nullptr;
        network_.hostingError = error;
        network_.relayRunning = server_ && server_->relayRunning();
    }
    if (s.hostServer) {
        url = "ws://127.0.0.1:" + std::to_string(s.serverPort);
        key = s.serverKey;
    }
    signaling_->configure(url, key);
}

std::vector<std::string> Engine::inviteLinks() const {
    const Settings s = config_->settings();
    std::vector<std::string> links;
    if (!s.hostServer || s.serverKey.empty()) return links;
    const std::string port = ":" + std::to_string(s.serverPort);
    if (!s.serverPublicAddress.empty()) {
        std::string a = s.serverPublicAddress;
        if (a.find(':') != std::string::npos && a.front() != '[') a = "[" + a + "]";
        links.push_back(net::makeInvite(a + port, s.serverKey));
    }
    for (const auto& a : localAddresses()) links.push_back(net::makeInvite(a + port, s.serverKey));
    return links;
}

void Engine::setUnattendedPassword(const std::string& password) {
    std::string sealed;
    if (!password.empty()) {
        const std::string secret = deriveUnattendedSecret(password, identity_->publicKey());
        if (auto blob = crypto::sealSecret(Bytes(secret.begin(), secret.end()))) sealed = base64Encode(*blob);
    }
    config_->update([&](Settings& s) {
        s.unattendedSecret = sealed;
        if (!sealed.empty()) s.unattendedEnabled = true;
    });
    changed();
}

std::string Engine::unattendedSecret() {
    const Settings s = config_->settings();
    if (!s.unattendedEnabled || s.unattendedSecret.empty()) return {};
    auto blob = base64Decode(s.unattendedSecret);
    auto plain = blob ? crypto::unsealSecret(*blob) : std::nullopt;
    return plain ? std::string(plain->begin(), plain->end()) : std::string();
}

std::shared_ptr<ViewerSession> Engine::connect(const ConnectRequest& request, std::string& error) {
    ConnectRequest r = request;
    std::string id;
    for (char c : r.id) {
        if (c >= '0' && c <= '9')
            id += c;
        else if (c != ' ' && c != '-')
            id += 'x';
    }
    r.id = id;
    if (id.size() != 9 || id.find('x') != std::string::npos) {
        error = "badid";
        return nullptr;
    }
    if (id == identity_->id()) {
        error = "self";
        return nullptr;
    }
    if (network().status != net::ServerStatus::Online) {
        error = "serveroffline";
        return nullptr;
    }
    std::shared_ptr<ViewerSession> session;
    executor_.invoke([&] {
        for (auto& v : viewers()) {
            if (v->peerId() == id && v->snapshot().state != ViewerState::Ended) {
                session = v;  // already connected or connecting
                return;
            }
        }
        {
            std::lock_guard lock(mutex_);
            const auto active = std::count_if(viewers_.begin(), viewers_.end(), [](const auto& v) {
                return v->snapshot().state != ViewerState::Ended;
            });
            if (active >= static_cast<ptrdiff_t>(kMaxViewers)) {
                error = "toomany";
                return;
            }
        }
        session = std::make_shared<ViewerSession>(*this, r, "");
        {
            std::lock_guard lock(mutex_);
            viewers_.push_back(session);
        }
        session->start();
    });
    changed();
    return session;
}

std::shared_ptr<HostSession> Engine::hostSession() const {
    std::lock_guard lock(mutex_);
    return host_;
}

std::vector<std::shared_ptr<ViewerSession>> Engine::viewers() const {
    std::lock_guard lock(mutex_);
    return viewers_;
}

void Engine::forgetViewer(const std::shared_ptr<ViewerSession>& viewer) {
    executor_.post([this, viewer] {
        viewer->end("local");
        {
            std::lock_guard lock(mutex_);
            std::erase(viewers_, viewer);
        }
        retire(viewer);
        changed();
    });
}

void Engine::disconnectIncoming() {
    if (auto h = hostSession()) h->disconnect();
}

void Engine::disconnectAll() {
    disconnectIncoming();
    for (auto& v : viewers()) v->disconnect();
}

bool Engine::sendSignal(const std::string& to, const Json& body) {
    if (!signaling_) return false;
    return signaling_->send(to, net::sealEnvelope(*identity_, to, body));
}

net::PeerOptions Engine::peerOptions() {
    const Settings s = config_->settings();
    net::PeerOptions o;
    o.stunServer = s.stunServer;
    if (!o.stunServer.empty() && o.stunServer.rfind("stun:", 0) != 0) o.stunServer = "stun:" + o.stunServer;
    if (signaling_) o.serverRelay = signaling_->relayInfo();
    if (!s.turnUrl.empty()) {
        std::string t = s.turnUrl;
        if (t.rfind("turn:", 0) == 0) t = t.substr(5);
        const std::string url = net::normalizeServerUrl(t);
        if (!url.empty()) {
            o.customRelay.host = net::serverHost(url);
            const auto colon = url.rfind(':');
            int port = colon == std::string::npos ? 0 : atoi(url.c_str() + colon + 1);
            if (port == net::kDefaultServerPort && t.find(std::to_string(port)) == std::string::npos) port = 3478;
            o.customRelay.port = static_cast<uint16_t>(port);
            o.customRelay.user = s.turnUser;
            o.customRelay.password = s.turnPassword;
        }
    }
    return o;
}

void Engine::onRelay(const std::string& from, const Json& envelope) {
    std::string why;
    auto opened = verifier_.open(envelope, from, identity_->id(), &why);
    if (!opened) {
        FD_WARN("discarded signalling message from {}: {}", from, why);
        // tell a viewer waiting for this peer that clocks disagree
        if (why == "clock")
            for (auto& v : viewers())
                if (v->peerId() == from) v->end("clock");
        return;
    }
    const std::string kind = opened->body.value("k", "");
    const std::string sid = opened->body.value("sid", "");
    if (sid.empty() || sid.size() > 64) return;
    if (kind == "offer") return onOffer(*opened);
    auto host = hostSession();
    if (host && !host->ended() && host->sessionId() == sid && host->peerKey() == opened->publicKey) {
        host->handleSignal(opened->body);
        return;
    }
    for (auto& v : viewers())
        if (v->peerId() == from && v->sessionId() == sid) v->handleSignal(opened->publicKey, opened->body);
}

void Engine::onOffer(const net::OpenedEnvelope& m) {
    const std::string sid = m.body.value("sid", "");
    auto bye = [&](const char* reason) { sendSignal(m.from, {{"k", "bye"}, {"sid", sid}, {"reason", reason}}); };
    const Settings settings = config_->settings();
    if (!settings.allowIncoming) return bye("disabled");
    const uint64_t now = steadyMs();
    while (!offers_.empty() && now - offers_.front().second > 60000) offers_.pop_front();
    const auto fromSame =
        std::count_if(offers_.begin(), offers_.end(), [&](const auto& o) { return o.first == m.from; });
    if (offers_.size() >= 40 || fromSame >= 12) return;  // flood: stay silent
    offers_.emplace_back(m.from, now);

    auto current = hostSession();
    bool lockOwed = false;
    if (current && !current->ended()) {
        const bool samePeerReconnecting = current->peerKey() == m.publicKey && m.body.value("resume", false) &&
                                          findResume(m.publicKey).has_value();
        const bool samePendingPeer =
            current->peerKey() == m.publicKey && current->snapshot().state != HostState::Active;
        if (!samePeerReconnecting && !samePendingPeer) return bye("busy");
        lockOwed = current->locks();
        current->end("replaced", false);
    }
    auto session = std::make_shared<HostSession>(*this, m.from, m.publicKey, sid);
    if (lockOwed) session->oweLock();
    {
        std::lock_guard lock(mutex_);
        host_ = session;
    }
    session->start(m.body);
    changed();
}

bool Engine::beginAuthAttempt() {
    const uint64_t now = steadyMs();
    if (now < lockedUntil_ || authPending_ >= 1) return false;
    if (lastFailure_ && now - lastFailure_ > 3600000) authFailures_ = 0;
    ++authPending_;
    return true;
}

void Engine::endAuthAttempt(bool success, AuthMethod method) {
    if (authPending_ > 0) --authPending_;
    if (success) {
        authFailures_ = codeFailures_ = 0;
        lockedUntil_ = 0;
        return;
    }
    lastFailure_ = steadyMs();
    ++authFailures_;
    if (authFailures_ >= 5) {
        const uint64_t seconds = std::min(60ull << std::min(authFailures_ - 5, 6), 3600ull);
        lockedUntil_ = lastFailure_ + seconds * 1000;
        FD_WARN("too many failed attempts: password logins locked for {} s", seconds);
    }
    if (method == AuthMethod::Code && ++codeFailures_ >= 3) {
        codeFailures_ = 0;
        renewCode();
    }
}

void Engine::grantResume(const Bytes& publicKey, const ResumeGrant& grant) {
    resume_[publicKey] = {grant, 0, ++resumeSerial_};
}

std::optional<ResumeGrant> Engine::findResume(const Bytes& publicKey) {
    auto it = resume_.find(publicKey);
    if (it == resume_.end()) return std::nullopt;
    if (it->second.expires && steadyMs() > it->second.expires) {
        resume_.erase(it);
        return std::nullopt;
    }
    return it->second.grant;
}

void Engine::revokeResume(const Bytes& publicKey) { resume_.erase(publicKey); }

void Engine::expireResumeLater(const Bytes& publicKey) {
    auto it = resume_.find(publicKey);
    if (it != resume_.end()) it->second.expires = steadyMs() + kResumeWindowMs;
}

void Engine::sessionEnded(const std::shared_ptr<SessionBase>& session) {
    auto host = hostSession();
    if (host && static_cast<SessionBase*>(host.get()) == session.get()) {
        const bool wasAuthorised = host->snapshot().activeSinceMs != 0;
        // keep the object briefly so late callbacks and the UI can finish with it
        executor_.postDelayed(400, [this, host, wasAuthorised] {
            bool cleared = false;
            {
                std::lock_guard lock(mutex_);
                if (host_ == host) {
                    host_.reset();
                    cleared = true;
                }
            }
            retire(host);
            if (cleared && wasAuthorised && config_->settings().renewCodeAfterSession) renewCode();
            changed();
        });
    }
}

void Engine::retire(std::shared_ptr<void> object) {
    executor_.postDelayed(2000, [object = std::move(object)] {});
}

}  // namespace fd
