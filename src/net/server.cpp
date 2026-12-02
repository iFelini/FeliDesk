#include "net/server.h"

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
#endif

#include <juice/juice.h>
#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>

#include <json.hpp>

#include "core/executor.h"
#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "net/relay_policy.h"

namespace fd::net {

using Json = nlohmann::json;

namespace {
constexpr size_t kMaxClients = 256;
constexpr int kMaxPerAddress = 16;
constexpr size_t kMaxUnregistered = 128;  // beyond this the oldest of them makes room
constexpr int kMaxAuthFailuresPerMinute = 10;
constexpr unsigned long kCredentialLifetimeMs = 24ul * 3600 * 1000;
// Messages are a few kilobytes: this much unread means the device is not reading.
constexpr size_t kMaxWaitingBytes = 1024 * 1024;
constexpr uint64_t kOwnAddressesLifetimeMs = 10000;

#ifndef _WIN32
// The addresses of this computer's network interfaces, each with the length of its network prefix.
std::vector<OwnAddress> ownAddresses() {
    std::vector<OwnAddress> out;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    auto prefixLength = [](const uint8_t* mask, size_t bytes) {
        int bits = 0;
        for (size_t i = 0; i < bytes; ++i)
            for (int b = 7; b >= 0 && (mask[i] >> b & 1); --b) ++bits;
        return bits;
    };
    for (const ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || !a->ifa_netmask) continue;
        char text[INET6_ADDRSTRLEN] = "";
        int bits = 0;
        if (a->ifa_addr->sa_family == AF_INET) {
            inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr, text, sizeof text);
            bits = prefixLength(reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(a->ifa_netmask)->sin_addr), 4);
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(a->ifa_addr)->sin6_addr, text, sizeof text);
            bits = prefixLength(reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(a->ifa_netmask)->sin6_addr), 16);
        } else {
            continue;
        }
        if (const auto address = parseIp(text)) out.push_back({*address, bits});
    }
    freeifaddrs(list);
    return out;
}
#else
std::vector<OwnAddress> ownAddresses() {
    std::vector<OwnAddress> out;
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buffer;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && r == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size);
        r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),
                                 &size);
    }
    if (r != NO_ERROR) return out;
    for (auto a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
            char text[INET6_ADDRSTRLEN] = "";
            const sockaddr* sa = u->Address.lpSockaddr;
            if (sa->sa_family == AF_INET)
                inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(sa)->sin_addr, text, sizeof text);
            else if (sa->sa_family == AF_INET6)
                inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr, text, sizeof text);
            if (const auto address = parseIp(text))
                out.push_back({*address, static_cast<int>(u->OnLinkPrefixLength)});
        }
    }
    return out;
}
#endif

std::string hostOnly(const std::string& address) {
    auto colon = address.rfind(':');
    return colon == std::string::npos ? address : address.substr(0, colon);
}
}  // namespace

struct RendezvousServer::Impl : std::enable_shared_from_this<RendezvousServer::Impl> {
    struct Client {
        std::shared_ptr<rtc::WebSocket> socket;
        std::string address;
        Bytes nonce;
        std::string id;
        Bytes publicKey;
        double tokens = 60;
        uint64_t refilled = steadyMs();
        uint64_t connected = steadyMs();
        uint64_t credentialsIssued = 0;
    };

    ServerConfig config;
    std::unique_ptr<rtc::WebSocketServer> listener;
    juice_server_t* relay = nullptr;
    std::map<rtc::WebSocket*, std::shared_ptr<Client>> clients;
    std::map<std::string, std::weak_ptr<Client>> byId;
    std::map<std::string, std::pair<int, uint64_t>> authFailures;  // address -> count, window start
    std::atomic<int> online{0};
    // what the relay thread needs to decide where it may send
    std::mutex rulesMutex;
    RelayRules rules;
    uint64_t ownListed = 0;
    Executor executor;

    void publishDevices() {
        std::vector<IpAddress> devices;
        for (const auto& [_, weak] : byId)
            if (const auto c = weak.lock())
                if (const auto address = parseIp(c->address)) devices.push_back(*address);
        std::lock_guard lock(rulesMutex);
        rules.devices = std::move(devices);
    }

    static int peerFilter(const char* address, uint16_t port, void* self) noexcept {
        try {
            auto& impl = *static_cast<Impl*>(self);
            const auto peer = parseIp(address);
            if (!peer) return 0;
            std::lock_guard lock(impl.rulesMutex);
            if (!impl.ownListed || steadyMs() - impl.ownListed > kOwnAddressesLifetimeMs) {
                impl.rules.own = ownAddresses();
                impl.ownListed = steadyMs();
            }
            // without the list of this computer's addresses nothing can be judged
            if (impl.rules.own.empty() || !relayAllowed(*peer, port, impl.rules)) {
                FD_WARN("relay: refused to forward to port {} of a protected address", port);
                return 0;
            }
            return 1;
        } catch (const std::exception&) {
            return 0;
        }
    }

    void start() {
        if (config.key.empty()) throw std::runtime_error("a server access key is required");
        rtc::WebSocketServer::Configuration ws;
        ws.port = config.port;
        ws.maxMessageSize = 64 * 1024;
        ws.connectionTimeout = std::chrono::seconds(10);
        if (!config.bindAddress.empty()) ws.bindAddress = config.bindAddress;
        if (!config.certificateFile.empty()) {
            ws.enableTls = true;
            ws.certificatePemFile = config.certificateFile;
            ws.keyPemFile = config.keyFile;
        }
        listener = std::make_unique<rtc::WebSocketServer>(ws);
        std::weak_ptr<Impl> weak = weak_from_this();
        listener->onClient([weak](std::shared_ptr<rtc::WebSocket> socket) {
            if (auto self = weak.lock()) self->accept(std::move(socket));
        });
        if (config.relay) startRelay();
        scheduleHousekeeping();
        FD_INFO("rendezvous server listening on port {} (relay {})", config.port, relay ? "on" : "off");
    }

    void startRelay() {
        juice_server_config_t j{};
        j.port = config.relayPort ? config.relayPort : config.port;
        j.max_allocations = 64;
        j.max_peers = 32;
        j.realm = "felidesk";
        j.relay_port_range_begin = config.relayPortBegin;
        j.relay_port_range_end = config.relayPortEnd;
        j.external_address = config.publicAddress.empty() ? nullptr : config.publicAddress.c_str();
        j.bind_address = config.bindAddress.empty() ? nullptr : config.bindAddress.c_str();
        // libjuice requires at least one credential to enable TURN; use an unguessable one.
        std::string user = "boot-" + hexEncode(crypto::randomBytes(8).data(), 8);
        std::string pass = base64Encode(crypto::randomBytes(24));
        juice_server_credentials_t cred{user.c_str(), pass.c_str(), 1};
        j.credentials = &cred;
        j.credentials_count = 1;
        rules.relayBegin = config.relayPortBegin;
        rules.relayEnd = config.relayPortEnd;
        j.cb_peer_filter = &Impl::peerFilter;
        j.user_ptr = this;
        relay = juice_server_create(&j);
        if (!relay) FD_WARN("STUN/TURN relay could not start on UDP port {}", j.port);
    }

    void accept(std::shared_ptr<rtc::WebSocket> socket) {
        auto client = std::make_shared<Client>();
        client->socket = socket;
        client->address = hostOnly(socket->remoteAddress().value_or("?"));
        executor.post([this, client] { admit(client); });
        std::weak_ptr<Impl> weak = weak_from_this();
        std::weak_ptr<Client> wc = client;
        socket->onOpen([weak, wc] {
            auto self = weak.lock();
            if (!self) return;
            self->executor.post([self = self.get(), wc] {
                if (auto c = wc.lock()) self->opened(c);
            });
        });
        socket->onMessage([weak, wc](rtc::message_variant data) {
            auto self = weak.lock();
            if (!self || !std::holds_alternative<std::string>(data)) return;
            self->executor.post([self = self.get(), wc, text = std::get<std::string>(std::move(data))] {
                if (auto c = wc.lock()) self->message(c, text);
            });
        });
        socket->onClosed([weak, wc] {
            auto self = weak.lock();
            if (!self) return;
            self->executor.post([self = self.get(), wc] {
                if (auto c = wc.lock()) self->drop(c);
            });
        });
    }

    void send(const std::shared_ptr<Client>& c, const Json& j) {
        try {
            if (c->socket->isOpen())
                c->socket->send(j.dump(-1, ' ', false, Json::error_handler_t::replace));
        } catch (const std::exception&) {
        }
    }

    void refuse(const std::shared_ptr<Client>& c, const char* code) {
        send(c, {{"t", "error"}, {"code", code}});
        c->socket->close();
    }

    // Whether a connection still has its place.
    bool admitted(const std::shared_ptr<Client>& c) const {
        const auto it = clients.find(c->socket.get());
        return it != clients.end() && it->second == c;
    }

    // Limits that hold before anything is said: connections that stay silent must not keep
    // devices out, whether or not whoever opens them knows the key.
    void admit(const std::shared_ptr<Client>& c) {
        int same = 0;
        size_t unregistered = 0;
        auto oldest = clients.end();
        for (auto it = clients.begin(); it != clients.end(); ++it) {
            if (it->second->address == c->address) ++same;
            if (!it->second->id.empty()) continue;
            ++unregistered;
            if (oldest == clients.end() || it->second->connected < oldest->second->connected) oldest = it;
        }
        if (same >= kMaxPerAddress) return c->socket->close();
        if (unregistered >= kMaxUnregistered || clients.size() >= kMaxClients) {
            if (oldest == clients.end()) return c->socket->close();  // all places hold devices
            oldest->second->socket->close();
            clients.erase(oldest);  // it had not registered
        }
        clients[c->socket.get()] = c;
    }

    void opened(const std::shared_ptr<Client>& c) {
        if (!admitted(c)) return;
        auto f = authFailures.find(c->address);
        if (f != authFailures.end() && f->second.first >= kMaxAuthFailuresPerMinute &&
            steadyMs() - f->second.second < 60000)
            return refuse(c, "rate");
        c->nonce = crypto::randomBytes(32);
        send(c, {{"t", "challenge"}, {"nonce", base64Encode(c->nonce)}});
    }

    void authFailed(const std::shared_ptr<Client>& c, const char* code) {
        auto& f = authFailures[c->address];
        if (steadyMs() - f.second > 60000) f = {0, steadyMs()};
        ++f.first;
        FD_WARN("registration refused from {}: {}", c->address, code);
        refuse(c, code);
    }

    void message(const std::shared_ptr<Client>& c, const std::string& text) {
        if (!admitted(c)) return;
        const uint64_t now = steadyMs();
        c->tokens = std::min(120.0, c->tokens + (now - c->refilled) * 0.04);
        c->refilled = now;
        if (--c->tokens < 0) return refuse(c, "rate");
        Json j = parseJson(text);
        if (!j.is_object() || !j.contains("t") || !j["t"].is_string()) return;
        const std::string type = j["t"];
        auto str = [&](const char* k) {
            return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
        };
        if (type == "register") {
            if (!c->id.empty() || c->nonce.empty()) return;
            auto pub = base64Decode(str("pub"));
            auto sig = base64Decode(str("sig"));
            auto mac = base64Decode(str("mac"));
            if (!pub || !sig || !mac || pub->size() != 64 || mac->size() != 32) return authFailed(c, "malformed");
            const std::string nonce = base64Encode(c->nonce);
            auto expected = crypto::hmacSha256(Bytes(config.key.begin(), config.key.end()),
                                               "FeliDesk-server-v1\n" + nonce + "\n" + str("pub"));
            if (!crypto::constantTimeEqual(expected.data(), mac->data(), 32)) return authFailed(c, "key");
            if (!crypto::verifySignature(*pub, "FeliDesk-register-v1\n" + nonce, *sig))
                return authFailed(c, "signature");
            const std::string id = crypto::deviceIdFromPublicKey(*pub);
            if (auto it = byId.find(id); it != byId.end()) {
                if (auto old = it->second.lock()) {
                    // The same key reconnecting replaces its stale session; another key is refused.
                    if (old->publicKey != *pub) return refuse(c, "idtaken");
                    old->id.clear();
                    old->socket->close();
                    --online;
                }
            }
            c->id = id;
            c->publicKey = *pub;
            byId[id] = c;
            ++online;
            publishDevices();
            Json reply = {{"t", "registered"}, {"id", id}};
            if (relay) reply["ice"] = issueCredentials(c);
            send(c, reply);
            FD_INFO("device {} registered from {}", id, c->address);
            return;
        }
        if (c->id.empty()) return refuse(c, "unregistered");
        if (type == "relay") {
            const std::string to = str("to");
            if (!j.contains("env") || !j["env"].is_object()) return;
            auto it = byId.find(to);
            auto target = it != byId.end() ? it->second.lock() : nullptr;
            if (!target) {
                send(c, {{"t", "undeliverable"}, {"to", to}});
                return;
            }
            // nothing more is kept for a device that is not reading what it already has waiting
            if (target->socket->bufferedAmount() > kMaxWaitingBytes) {
                send(c, {{"t", "undeliverable"}, {"to", to}});
                return;
            }
            send(target, {{"t", "relay"}, {"from", c->id}, {"env", j["env"]}});
        }
    }

    Json issueCredentials(const std::shared_ptr<Client>& c) {
        const std::string user = "fd-" + hexEncode(crypto::randomBytes(9).data(), 9);
        const std::string pass = base64Encode(crypto::randomBytes(24));
        juice_server_credentials_t cred{user.c_str(), pass.c_str(), 4};
        if (juice_server_add_credentials(relay, &cred, kCredentialLifetimeMs) != 0) return Json::object();
        c->credentialsIssued = steadyMs();
        const int port = config.relayPort ? config.relayPort : config.port;
        return {{"port", port}, {"user", user}, {"pass", pass}};
    }

    void drop(const std::shared_ptr<Client>& c) {
        if (!c->id.empty()) {
            auto it = byId.find(c->id);
            if (it != byId.end() && it->second.lock() == c) {
                byId.erase(it);
                --online;
                publishDevices();
            }
        }
        clients.erase(c->socket.get());
    }

    void scheduleHousekeeping() {
        executor.postDelayed(5000, [this] {
            const uint64_t now = steadyMs();
            for (auto& [_, c] : clients) {
                if (c->id.empty() && now - c->connected > 15000) c->socket->close();
                // refresh relay credentials well before they expire
                if (relay && !c->id.empty() && now - c->credentialsIssued > kCredentialLifetimeMs / 2)
                    send(c, {{"t", "ice"}, {"ice", issueCredentials(c)}});
            }
            std::erase_if(clients, [](const auto& kv) { return kv.second->socket->isClosed(); });
            std::erase_if(byId, [](const auto& kv) { return kv.second.expired(); });
            online = static_cast<int>(byId.size());
            publishDevices();
            std::erase_if(authFailures, [&](const auto& kv) { return now - kv.second.second > 60000; });
            scheduleHousekeeping();
        });
    }

    void shutdown() {
        if (listener) {
            listener->onClient(nullptr);
            listener->stop();
        }
        executor.invoke([this] {
            for (auto& [_, c] : clients) {
                c->socket->resetCallbacks();
                c->socket->close();
            }
            clients.clear();
            byId.clear();
        });
        executor.stop();
        listener.reset();
        if (relay) {
            juice_server_destroy(relay);
            relay = nullptr;
        }
    }
};

RendezvousServer::RendezvousServer(ServerConfig config) : impl_(std::make_shared<Impl>()) {
    impl_->config = std::move(config);
    try {
        impl_->start();
    } catch (...) {
        impl_->shutdown();
        throw;
    }
}

RendezvousServer::~RendezvousServer() { impl_->shutdown(); }

int RendezvousServer::onlineDevices() const { return impl_->online; }
bool RendezvousServer::relayRunning() const { return impl_->relay != nullptr; }

}  // namespace fd::net
