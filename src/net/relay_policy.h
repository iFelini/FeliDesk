// Where the built-in relay may send datagrams. A device that knows the server key can ask the
// relay to forward to any address: without these rules it could reach the services of the
// computer running the server and the other machines of its network.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fd::net {

struct IpAddress {
    bool v6 = false;
    std::array<uint8_t, 16> bytes{};  // the first four for IPv4
    bool operator==(const IpAddress&) const = default;
};

// Numeric addresses only, with or without brackets and zone. IPv4-mapped ones become IPv4.
std::optional<IpAddress> parseIp(std::string text);

// An address of this computer, with the length of its network prefix.
struct OwnAddress {
    IpAddress address;
    int prefix = 32;
};

struct RelayRules {
    std::vector<OwnAddress> own;     // this computer
    std::vector<IpAddress> devices;  // where the registered devices connect from
    uint16_t relayBegin = 0, relayEnd = 0;
};

// Never loopback, link-local, multicast or broadcast, never a port below 1024. Inside the
// server's network only this computer and registered devices, and only on the ports that
// connections use. Every other address (the Internet) is allowed.
bool relayAllowed(const IpAddress& peer, uint16_t port, const RelayRules& rules);

}  // namespace fd::net
