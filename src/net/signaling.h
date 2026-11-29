// Client side of the rendezvous protocol: registers this device, relays signed envelopes,
// reconnects automatically and keeps the server-issued STUN/TURN credentials.
#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include <json.hpp>

#include "core/executor.h"
#include "crypto/crypto.h"

namespace rtc {
class WebSocket;
}

namespace fd::net {

using Json = nlohmann::json;

inline constexpr uint16_t kDefaultServerPort = 21116;

// Accepts "host", "host:port", "[v6]:port", "ws://..." or "wss://...".
std::string normalizeServerUrl(const std::string& input);
std::string serverHost(const std::string& url);

struct Invite {
    std::string url;
    std::string key;
};
// Invite strings look like felidesk://host:port/#KEY (felidesks:// for TLS).
std::string makeInvite(const std::string& hostAndPort, const std::string& key, bool tls = false);
std::optional<Invite> parseInvite(const std::string& text);

struct RelayInfo {
    std::string host;
    uint16_t port = 0;  // 0 = the server offers no STUN/TURN
    std::string user;
    std::string password;
};

enum class ServerStatus { NotConfigured, Connecting, Online, Offline };

class SignalingClient {
public:
    struct Callbacks {  // all invoked on the executor
        std::function<void(ServerStatus, const std::string& error)> status;
        std::function<void(const std::string& from, const Json& envelope)> relay;
        std::function<void(const std::string& to)> undeliverable;
    };
    SignalingClient(Executor& executor, std::shared_ptr<crypto::Identity> identity, Callbacks callbacks);
    ~SignalingClient();

    // The following must be called on the executor.
    void configure(const std::string& url, const std::string& key);
    bool send(const std::string& to, const Json& envelope);
    void stop();
    ServerStatus status() const { return status_; }
    RelayInfo relayInfo() const { return relay_; }

private:
    void open();
    void closeSocket();
    void onText(const std::string& text);
    void lost(const std::string& error);
    void setStatus(ServerStatus status, const std::string& error = {});

    Executor& executor_;
    std::shared_ptr<crypto::Identity> identity_;
    Callbacks callbacks_;
    std::shared_ptr<rtc::WebSocket> socket_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    std::string url_, key_, lastError_;
    uint64_t generation_ = 0;
    unsigned backoffMs_ = 1000;
    ServerStatus status_ = ServerStatus::NotConfigured;
    RelayInfo relay_;
};

}  // namespace fd::net
