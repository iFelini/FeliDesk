#include "net/relay_policy.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <cstring>

namespace fd::net {
namespace {

// where Windows, and the relay range of FeliDesk, put the ports of connections
constexpr uint16_t kConnectionPorts = 49152;

bool inPrefix(const IpAddress& a, const IpAddress& b, int bits) {
    if (a.v6 != b.v6) return false;
    bits = std::clamp(bits, 0, a.v6 ? 128 : 32);
    for (int i = 0; bits > 0; ++i, bits -= 8) {
        const uint8_t mask = bits >= 8 ? 0xFF : static_cast<uint8_t>(0xFF << (8 - bits));
        if ((a.bytes[i] & mask) != (b.bytes[i] & mask)) return false;
    }
    return true;
}

// Addresses that never lead to another computer's connection.
bool neverRelayed(const IpAddress& a) {
    const auto& b = a.bytes;
    if (!a.v6) return b[0] == 0 || b[0] == 127 || (b[0] == 169 && b[1] == 254) || b[0] >= 224;
    const bool zeroStart = std::all_of(b.begin(), b.begin() + 15, [](uint8_t v) { return v == 0; });
    if (zeroStart && b[15] <= 1) return true;         // :: and ::1
    if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return true;  // link-local
    return b[0] == 0xFF;                              // multicast
}

bool privateRange(const IpAddress& a) {
    const auto& b = a.bytes;
    if (!a.v6)
        return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168) ||
               (b[0] == 100 && (b[1] & 0xC0) == 64);
    return (b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0xC0);
}

}  // namespace

std::optional<IpAddress> parseIp(std::string text) {
    if (!text.empty() && text.front() == '[') {
        const auto close = text.find(']');
        if (close == std::string::npos) return std::nullopt;
        text = text.substr(1, close - 1);
    }
    if (const auto zone = text.find('%'); zone != std::string::npos) text.resize(zone);
    IpAddress out;
    in_addr v4{};
    if (inet_pton(AF_INET, text.c_str(), &v4) == 1) {
        std::memcpy(out.bytes.data(), &v4, 4);
        return out;
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, text.c_str(), &v6) != 1) return std::nullopt;
    std::memcpy(out.bytes.data(), &v6, 16);
    const auto& b = out.bytes;
    if (std::all_of(b.begin(), b.begin() + 10, [](uint8_t v) { return v == 0; }) && b[10] == 0xFF && b[11] == 0xFF) {
        IpAddress mapped;
        std::copy(b.begin() + 12, b.end(), mapped.bytes.begin());
        return mapped;
    }
    out.v6 = true;
    return out;
}

bool relayAllowed(const IpAddress& peer, uint16_t port, const RelayRules& rules) {
    if (neverRelayed(peer) || port < 1024) return false;
    const bool connectionPort =
        port >= kConnectionPorts || (rules.relayBegin && port >= rules.relayBegin && port <= rules.relayEnd);
    bool network = privateRange(peer);
    for (const auto& own : rules.own) {
        if (own.address == peer) return connectionPort;
        network = network || inPrefix(peer, own.address, own.prefix);
    }
    if (!network) return true;
    return connectionPort && std::find(rules.devices.begin(), rules.devices.end(), peer) != rules.devices.end();
}

}  // namespace fd::net
