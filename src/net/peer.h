// One encrypted peer-to-peer connection (WebRTC: ICE + DTLS + SCTP data channels).
#pragma once
#include <rtc/rtc.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <json.hpp>

#include "core/util.h"
#include "net/signaling.h"

namespace fd::net {

enum class Chan { Control = 0, Video = 1, Audio = 2, Input = 3, File = 4, Motion = 5 };
inline constexpr int kChannelCount = 6;

struct PeerOptions {
    bool offerer = false;
    std::string sessionId;
    std::string stunServer;     // "stun:host:port", optional
    RelayInfo serverRelay;      // STUN/TURN offered by the rendezvous server
    RelayInfo customRelay;      // user-configured TURN server
};

struct PeerStats {
    int rttMs = -1;
    bool relayed = false;
    std::string localType;   // host / srflx / prflx / relay
    std::string remoteType;
    std::string remoteAddress;
    bool ipv6 = false;
    uint64_t bytesSent = 0;
    uint64_t bytesReceived = 0;
};

class Peer : public std::enable_shared_from_this<Peer> {
public:
    struct Callbacks {  // invoked on network threads
        std::function<void(const Json&)> signal;  // body to sign and relay to the other side
        std::function<void()> open;               // all channels ready
        std::function<void(const std::string&)> lost;
        std::function<void(Chan, rtc::message_variant&&)> message;
    };

    static std::shared_ptr<Peer> create(const PeerOptions& options, Callbacks callbacks);
    ~Peer();

    void startOffer();
    void handleSignal(const Json& body);  // offer / answer / cand
    bool sendText(Chan channel, const std::string& text);
    bool sendBinary(Chan channel, const void* data, size_t size);
    bool sendBinary(Chan channel, const void* head, size_t headSize, const void* body, size_t bodySize);
    size_t buffered(Chan channel) const;
    size_t maxMessageSize() const;
    bool isOpen() const { return open_ && !closed_; }
    void close();

    std::string localFingerprint() const;
    std::string remoteFingerprint() const;
    PeerStats stats() const;

private:
    Peer() = default;
    void init(const PeerOptions& options, Callbacks callbacks);
    void channelOpened();
    void fail(const std::string& why);
    std::shared_ptr<rtc::DataChannel> channel(Chan c) const { return channels_[static_cast<int>(c)]; }

    std::shared_ptr<rtc::PeerConnection> pc_;
    std::shared_ptr<rtc::DataChannel> channels_[kChannelCount];
    Callbacks callbacks_;
    std::string sessionId_;
    bool offerer_ = false;
    std::mutex mutex_;
    bool remoteSet_ = false;
    std::vector<rtc::Candidate> pendingCandidates_;
    std::atomic<int> openCount_{0};
    std::atomic<bool> open_{false};
    std::atomic<bool> closed_{false};
    std::atomic<uint64_t> stateEpoch_{0};
};

void initNetworking();  // one-time global WebRTC/SCTP tuning
rtc::SctpSettings sctpSettings();  // the tuning it applies

// Asks a STUN server for this network's public IPv4 address. Blocks; empty on failure.
std::string detectPublicAddress(const std::string& stunServer, unsigned timeoutMs);

}  // namespace fd::net
