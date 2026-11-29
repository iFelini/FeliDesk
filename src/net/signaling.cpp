#include "net/signaling.h"

#include <rtc/rtc.hpp>

#include <algorithm>

#include "core/json.h"
#include "core/log.h"

namespace fd::net {

namespace {
std::string trim(std::string s) {
    auto space = [](unsigned char c) { return c <= ' '; };
    while (!s.empty() && space(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && space(s[i])) ++i;
    return s.substr(i);
}
}  // namespace

std::string normalizeServerUrl(const std::string& input) {
    std::string s = trim(input);
    if (s.empty()) return {};
    std::string scheme = "ws://";
    if (auto p = s.find("://"); p != std::string::npos) {
        scheme = s.substr(0, p + 3);
        s = s.substr(p + 3);
    }
    if (scheme != "ws://" && scheme != "wss://") return {};
    if (auto slash = s.find('/'); slash != std::string::npos) s.resize(slash);
    if (s.empty() || s.find_first_of(" @?#\\") != std::string::npos) return {};
    bool hasPort;
    if (s.front() == '[') {
        auto close = s.find(']');
        if (close == std::string::npos) return {};
        hasPort = close + 1 < s.size() && s[close + 1] == ':';
    } else if (std::count(s.begin(), s.end(), ':') > 1) {
        s = "[" + s + "]";  // bare IPv6 address
        hasPort = false;
    } else {
        hasPort = s.find(':') != std::string::npos;
    }
    if (!hasPort) s += ":" + std::to_string(kDefaultServerPort);
    return scheme + s;
}

std::string serverHost(const std::string& url) {
    std::string s = url;
    if (auto p = s.find("://"); p != std::string::npos) s = s.substr(p + 3);
    if (auto slash = s.find('/'); slash != std::string::npos) s.resize(slash);
    if (!s.empty() && s.front() == '[') return s.substr(1, s.find(']') - 1);
    if (auto colon = s.rfind(':'); colon != std::string::npos) s.resize(colon);
    return s;
}

std::string makeInvite(const std::string& hostAndPort, const std::string& key, bool tls) {
    return std::string(tls ? "felidesks://" : "felidesk://") + hostAndPort + "/#" + key;
}

std::optional<Invite> parseInvite(const std::string& text) {
    const std::string s = trim(text);
    const bool tls = s.starts_with("felidesks://");
    if (!tls && !s.starts_with("felidesk://")) return std::nullopt;
    std::string rest = s.substr(tls ? 12 : 11);
    auto hash = rest.find("/#");
    if (hash == std::string::npos) return std::nullopt;
    Invite inv;
    inv.url = normalizeServerUrl((tls ? "wss://" : "ws://") + rest.substr(0, hash));
    inv.key = rest.substr(hash + 2);
    if (inv.url.empty() || inv.key.empty() || inv.key.size() > 128) return std::nullopt;
    return inv;
}

SignalingClient::SignalingClient(Executor& executor, std::shared_ptr<crypto::Identity> identity, Callbacks callbacks)
    : executor_(executor), identity_(std::move(identity)), callbacks_(std::move(callbacks)) {}

SignalingClient::~SignalingClient() { closeSocket(); }

void SignalingClient::setStatus(ServerStatus status, const std::string& error) {
    if (status == status_ && error == lastError_) return;
    status_ = status;
    lastError_ = error;
    if (callbacks_.status) callbacks_.status(status, error);
}

void SignalingClient::configure(const std::string& url, const std::string& key) {
    closeSocket();
    url_ = normalizeServerUrl(url);
    key_ = key;
    backoffMs_ = 1000;
    relay_ = {};
    if (url_.empty() || key_.empty()) {
        setStatus(ServerStatus::NotConfigured);
        return;
    }
    open();
}

void SignalingClient::stop() {
    url_.clear();
    closeSocket();
    setStatus(ServerStatus::NotConfigured);
}

void SignalingClient::closeSocket() {
    ++generation_;
    if (socket_) {
        socket_->resetCallbacks();
        socket_->close();
        socket_.reset();
    }
}

void SignalingClient::open() {
    closeSocket();
    const uint64_t gen = generation_;
    setStatus(ServerStatus::Connecting, lastError_);
    rtc::WebSocket::Configuration config;
    config.connectionTimeout = std::chrono::seconds(10);
    config.pingInterval = std::chrono::seconds(15);
    config.maxOutstandingPings = 2;
    config.maxMessageSize = 64 * 1024;
    // Mbed TLS ships no trust store. wss:// still encrypts the transport; authenticity of
    // peers never depends on it because every envelope is signed end to end.
    config.disableTlsVerification = true;
    try {
        socket_ = std::make_shared<rtc::WebSocket>(config);
        std::weak_ptr<int> alive = alive_;
        Executor* ex = &executor_;
        auto post = [this, alive, ex, gen](std::function<void()> fn) {
            ex->post([this, alive, gen, fn = std::move(fn)] {
                if (!alive.expired() && gen == generation_) fn();
            });
        };
        socket_->onMessage([this, post](rtc::message_variant data) {
            if (auto text = std::get_if<std::string>(&data)) post([this, t = *text] { onText(t); });
        });
        socket_->onClosed([this, post] { post([this] { lost("unreachable"); }); });
        socket_->onError([this, post](std::string error) {
            FD_WARN("rendezvous connection error: {}", error);
            post([this] { lost("unreachable"); });
        });
        socket_->open(url_);
    } catch (const std::exception& e) {
        FD_WARN("cannot open rendezvous connection: {}", e.what());
        lost("unreachable");
    }
}

void SignalingClient::lost(const std::string& error) {
    closeSocket();
    if (url_.empty()) return;
    // A server-provided reason (wrong key, ...) is more useful than the generic close.
    std::string shown = error;
    if (error == "unreachable" && (lastError_ == "key" || lastError_ == "idtaken" || lastError_ == "rate"))
        shown = lastError_;
    setStatus(ServerStatus::Offline, shown);
    const uint64_t gen = generation_;
    std::weak_ptr<int> alive = alive_;
    const unsigned delay = (shown == "key" || shown == "idtaken" || shown == "rate") ? 30000 : backoffMs_;
    backoffMs_ = std::min(backoffMs_ * 2, 30000u);
    executor_.postDelayed(delay, [this, alive, gen] {
        if (!alive.expired() && gen == generation_ && !url_.empty()) open();
    });
}

void SignalingClient::onText(const std::string& text) {
    Json j = parseJson(text);
    if (!j.is_object() || !j.contains("t") || !j["t"].is_string()) return;
    const std::string type = j["t"];
    auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string(); };
    auto readIce = [&](const Json& ice) {
        if (!ice.is_object() || !ice.contains("port")) return;
        relay_.host = serverHost(url_);
        relay_.port = static_cast<uint16_t>(ice.value("port", 0));
        relay_.user = ice.value("user", "");
        relay_.password = ice.value("pass", "");
    };
    try {
        if (type == "challenge") {
            const std::string nonce = str("nonce");
            const std::string pub = base64Encode(identity_->publicKey());
            auto mac = crypto::hmacSha256(Bytes(key_.begin(), key_.end()),
                                          "FeliDesk-server-v1\n" + nonce + "\n" + pub);
            Json reg = {{"t", "register"},
                        {"pub", pub},
                        {"sig", base64Encode(identity_->sign("FeliDesk-register-v1\n" + nonce))},
                        {"mac", base64Encode(mac.data(), mac.size())}};
            socket_->send(reg.dump());
        } else if (type == "registered") {
            backoffMs_ = 1000;
            if (j.contains("ice")) readIce(j["ice"]);
            setStatus(ServerStatus::Online);
        } else if (type == "ice") {
            if (j.contains("ice")) readIce(j["ice"]);
        } else if (type == "error") {
            lost(str("code"));
        } else if (type == "relay") {
            if (callbacks_.relay && j.contains("env")) callbacks_.relay(str("from"), j["env"]);
        } else if (type == "undeliverable") {
            if (callbacks_.undeliverable) callbacks_.undeliverable(str("to"));
        }
    } catch (const std::exception& e) {
        FD_WARN("bad rendezvous message: {}", e.what());
    }
}

bool SignalingClient::send(const std::string& to, const Json& envelope) {
    if (status_ != ServerStatus::Online || !socket_) return false;
    try {
        Json m = {{"t", "relay"}, {"to", to}, {"env", envelope}};
        socket_->send(m.dump(-1, ' ', false, Json::error_handler_t::replace));
        return true;
    } catch (const std::exception& e) {
        FD_WARN("cannot send to rendezvous server: {}", e.what());
        return false;
    }
}

}  // namespace fd::net
