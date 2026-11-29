// Self-hostable rendezvous server (WebSocket) with optional STUN/TURN relay (libjuice).
// It only introduces peers: it sees device IDs and connection metadata, never session data.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace fd::net {

struct ServerConfig {
    uint16_t port = 21116;        // TCP: signalling
    std::string key;              // shared access key; required to register
    bool relay = true;            // also serve STUN and TURN
    uint16_t relayPort = 0;       // UDP; 0 = same number as `port`
    std::string publicAddress;    // external IP announced for relayed traffic (behind NAT)
    uint16_t relayPortBegin = 49160;
    uint16_t relayPortEnd = 49200;
    std::string certificateFile;  // PEM; with keyFile enables wss://
    std::string keyFile;
    std::string bindAddress;      // empty = all interfaces (IPv4 and IPv6)
};

class RendezvousServer {
public:
    explicit RendezvousServer(ServerConfig config);  // throws if the ports cannot be opened
    ~RendezvousServer();
    RendezvousServer(const RendezvousServer&) = delete;
    RendezvousServer& operator=(const RendezvousServer&) = delete;

    int onlineDevices() const;
    bool relayRunning() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace fd::net
