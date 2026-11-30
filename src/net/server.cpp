#include "net/server.h"

#include <juice/juice.h>
#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <map>

#include <json.hpp>

#include "core/executor.h"
#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"

namespace fd::net {

using Json = nlohmann::json;

namespace {
constexpr size_t kMaxClients = 256;
constexpr int kMaxPerAddress = 16;
constexpr size_t kMaxUnregistered = 128;  // beyond this the oldest of them makes room
constexpr int kMaxAuthFailuresPerMinute = 10;
constexpr unsigned long kCredentialLifetimeMs = 24ul * 3600 * 1000;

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
    Executor executor;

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
            clients.erase(oldest);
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
