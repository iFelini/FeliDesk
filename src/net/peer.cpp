#include "net/peer.h"

#include <chrono>
#include <condition_variable>
#include <thread>

#include "core/log.h"

namespace fd::net {

using namespace std::chrono_literals;

rtc::SctpSettings sctpSettings() {
    rtc::SctpSettings s;
    s.recvBufferSize = 8 * 1024 * 1024;
    s.sendBufferSize = 8 * 1024 * 1024;
    s.maxChunksOnQueue = 10240;
    s.initialCongestionWindow = 32;
    s.maxBurst = 32;
    s.delayedSackTime = 10ms;
    s.minRetransmitTimeout = 150ms;
    s.maxRetransmitTimeout = 3000ms;
    s.initialRetransmitTimeout = 500ms;
    s.heartbeatInterval = 5s;
    return s;
}

void initNetworking() {
    static std::once_flag once;
    std::call_once(once, [] {
        rtc::InitLogger(rtc::LogLevel::Warning, [](rtc::LogLevel level, std::string message) {
            logWrite(level <= rtc::LogLevel::Error ? "ERROR" : "WARN ", "rtc: " + message);
        });
        rtc::SetSctpSettings(sctpSettings());
    });
}

std::shared_ptr<Peer> Peer::create(const PeerOptions& options, Callbacks callbacks) {
    std::shared_ptr<Peer> p(new Peer());
    p->init(options, std::move(callbacks));
    return p;
}

void Peer::init(const PeerOptions& o, Callbacks callbacks) {
    initNetworking();
    callbacks_ = std::move(callbacks);
    sessionId_ = o.sessionId;
    offerer_ = o.offerer;

    rtc::Configuration config;
    config.disableAutoNegotiation = true;
    config.maxMessageSize = 8 * 1024 * 1024;
    if (!o.stunServer.empty()) {
        try {
            config.iceServers.emplace_back(o.stunServer);
        } catch (const std::exception& e) {
            FD_WARN("ignoring invalid STUN server: {}", e.what());
        }
    }
    auto addRelay = [&](const RelayInfo& r) {
        if (r.host.empty() || !r.port) return;
        config.iceServers.emplace_back(r.host, r.port);  // as STUN
        if (!r.user.empty())
            config.iceServers.emplace_back(r.host, r.port, r.user, r.password, rtc::IceServer::RelayType::TurnUdp);
    };
    // A relay is only used when no direct candidate pair works (ICE priority order).
    addRelay(o.customRelay);
    addRelay(o.serverRelay);

    pc_ = std::make_shared<rtc::PeerConnection>(config);
    std::weak_ptr<Peer> weak = weak_from_this();

    pc_->onLocalDescription([weak](rtc::Description d) {
        auto self = weak.lock();
        if (!self || self->closed_) return;
        self->callbacks_.signal({{"k", d.typeString()}, {"sid", self->sessionId_}, {"sdp", std::string(d)}});
    });
    pc_->onLocalCandidate([weak](rtc::Candidate c) {
        auto self = weak.lock();
        if (!self || self->closed_) return;
        self->callbacks_.signal(
            {{"k", "cand"}, {"sid", self->sessionId_}, {"cand", c.candidate()}, {"mid", c.mid()}});
    });
    pc_->onStateChange([weak](rtc::PeerConnection::State state) {
        auto self = weak.lock();
        if (!self || self->closed_) return;
        using S = rtc::PeerConnection::State;
        const uint64_t epoch = ++self->stateEpoch_;
        if (state == S::Failed)
            self->fail("failed");
        else if (state == S::Closed)
            self->fail("closed");
        else if (state == S::Disconnected) {
            // ICE may recover on its own; give it a short grace period.
            std::thread([weak, epoch] {
                std::this_thread::sleep_for(8s);
                if (auto p = weak.lock())
                    if (!p->closed_ && p->stateEpoch_ == epoch) p->fail("disconnected");
            }).detach();
        }
    });

    for (int i = 0; i < kChannelCount; ++i) {
        // Channels are negotiated by number: an older peer simply has no "motion" channel,
        // and nothing is sent on it unless the other side says it listens.
        static const char* names[] = {"control", "video", "audio", "input", "file", "motion"};
        rtc::DataChannelInit init;
        init.negotiated = true;
        init.id = static_cast<uint16_t>(i);
        const Chan kind = static_cast<Chan>(i);
        if (kind == Chan::Video) {
            init.reliability.unordered = true;
#ifdef _WIN32
            init.reliability.maxPacketLifeTime = 400ms;
#else
            // A key frame of a few hundred KB takes seconds on a slow line, and what has not left by
            // then is dropped, and the whole frame with it: asked for again, again too large, and
            // for long no picture comes. A viewer gives up on a missing frame much sooner anyway.
            // (Each side sets this for what it sends; it concerns a computer on Linux being viewed. On
            // Windows, measured on narrow lines, a longer life brought nothing and cost older viewers.)
            init.reliability.maxPacketLifeTime = 3000ms;
#endif
        } else if (kind == Chan::Audio || kind == Chan::Motion) {
            init.reliability.unordered = true;
            init.reliability.maxRetransmits = 0u;
        }
        auto dc = pc_->createDataChannel(names[i], init);
        dc->onOpen([weak] {
            if (auto self = weak.lock()) self->channelOpened();
        });
        dc->onClosed([weak] {
            if (auto self = weak.lock())
                if (!self->closed_) self->fail("closed");
        });
        dc->onMessage([weak, kind](rtc::message_variant data) {
            auto self = weak.lock();
            if (self && !self->closed_) self->callbacks_.message(kind, std::move(data));
        });
        channels_[i] = std::move(dc);
    }
}

Peer::~Peer() { close(); }

void Peer::channelOpened() {
    if (++openCount_ == kChannelCount && !closed_) {
        open_ = true;
        callbacks_.open();
    }
}

void Peer::fail(const std::string& why) {
    std::function<void(const std::string&)> lost;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        lost = std::move(callbacks_.lost);
        callbacks_.lost = nullptr;
    }
    open_ = false;
    if (lost) lost(why);
}

void Peer::startOffer() {
    if (pc_) pc_->setLocalDescription(rtc::Description::Type::Offer);
}

void Peer::handleSignal(const Json& body) {
    if (closed_ || !pc_) return;
    try {
        const std::string kind = body.value("k", "");
        if (kind == "offer" || kind == "answer") {
            if ((kind == "offer") == offerer_) return;
            {
                std::lock_guard lock(mutex_);
                if (remoteSet_) return;  // exactly one description per connection
            }
            pc_->setRemoteDescription(rtc::Description(body.value("sdp", ""), kind));
            if (kind == "offer") pc_->setLocalDescription(rtc::Description::Type::Answer);
            std::vector<rtc::Candidate> pending;
            {
                std::lock_guard lock(mutex_);
                remoteSet_ = true;
                pending.swap(pendingCandidates_);
            }
            for (auto& c : pending) pc_->addRemoteCandidate(c);
        } else if (kind == "cand") {
            rtc::Candidate c(body.value("cand", ""), body.value("mid", ""));
            {
                std::lock_guard lock(mutex_);
                if (!remoteSet_) {
                    if (pendingCandidates_.size() < 64) pendingCandidates_.push_back(std::move(c));
                    return;
                }
            }
            pc_->addRemoteCandidate(c);
        }
    } catch (const std::exception& e) {
        FD_WARN("invalid signalling data: {}", e.what());
    }
}

bool Peer::sendText(Chan c, const std::string& text) {
    if (!isOpen()) return false;
    try {
        channel(c)->send(text);
        return true;
    } catch (const std::exception& e) {
        FD_WARN("send failed: {}", e.what());
        return false;
    }
}

bool Peer::sendBinary(Chan c, const void* data, size_t size) {
    if (!isOpen()) return false;
    try {
        channel(c)->send(static_cast<const std::byte*>(data), size);
        return true;
    } catch (const std::exception& e) {
        FD_WARN("send failed: {}", e.what());
        return false;
    }
}

bool Peer::sendBinary(Chan c, const void* head, size_t headSize, const void* body, size_t bodySize) {
    if (!isOpen()) return false;
    try {
        rtc::binary b(headSize + bodySize);
        memcpy(b.data(), head, headSize);
        if (bodySize) memcpy(b.data() + headSize, body, bodySize);
        channel(c)->send(std::move(b));
        return true;
    } catch (const std::exception& e) {
        FD_WARN("send failed: {}", e.what());
        return false;
    }
}

size_t Peer::buffered(Chan c) const {
    if (!isOpen()) return 0;
    try {
        return channel(c)->bufferedAmount();
    } catch (const std::exception&) {
        return 0;
    }
}

size_t Peer::maxMessageSize() const {
    return isOpen() ? channels_[0]->maxMessageSize() : 0;
}

void Peer::close() {
    if (closed_.exchange(true)) return;
    open_ = false;
    try {
        for (auto& c : channels_)
            if (c) c->resetCallbacks();
        if (pc_) {
            pc_->resetCallbacks();
            pc_->close();
        }
    } catch (const std::exception& e) {
        FD_WARN("close: {}", e.what());
    }
}

static std::string fingerprintOf(const std::optional<rtc::Description>& d) {
    if (!d) return {};
    auto fp = d->fingerprint();
    if (!fp) return {};
    std::string v = fp->value;
    for (auto& c : v) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    return v;
}

std::string Peer::localFingerprint() const { return pc_ ? fingerprintOf(pc_->localDescription()) : std::string(); }
std::string Peer::remoteFingerprint() const { return pc_ ? fingerprintOf(pc_->remoteDescription()) : std::string(); }

PeerStats Peer::stats() const {
    PeerStats s;
    if (!pc_ || closed_) return s;
    try {
        if (auto rtt = pc_->rtt()) s.rttMs = static_cast<int>(rtt->count());
        s.bytesSent = pc_->bytesSent();
        s.bytesReceived = pc_->bytesReceived();
        rtc::Candidate local, remote;
        if (pc_->getSelectedCandidatePair(&local, &remote)) {
            auto name = [](rtc::Candidate::Type t) -> std::string {
                switch (t) {
                    case rtc::Candidate::Type::Host: return "host";
                    case rtc::Candidate::Type::ServerReflexive: return "srflx";
                    case rtc::Candidate::Type::PeerReflexive: return "prflx";
                    case rtc::Candidate::Type::Relayed: return "relay";
                    default: return "?";
                }
            };
            s.localType = name(local.type());
            s.remoteType = name(remote.type());
            s.relayed = local.type() == rtc::Candidate::Type::Relayed || remote.type() == rtc::Candidate::Type::Relayed;
            if (auto a = remote.address()) s.remoteAddress = *a;
            s.ipv6 = remote.family() == rtc::Candidate::Family::Ipv6;
        }
    } catch (const std::exception&) {
    }
    return s;
}

}  // namespace fd::net
namespace fd::net {

std::string detectPublicAddress(const std::string& stunServer, unsigned timeoutMs) {
    initNetworking();
    struct Result {
        std::mutex mutex;
        std::condition_variable cv;
        std::string address;
        bool done = false;
    };
    auto result = std::make_shared<Result>();
    try {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        config.iceServers.emplace_back(stunServer.rfind("stun:", 0) == 0 ? stunServer : "stun:" + stunServer);
        rtc::PeerConnection pc(config);
        pc.onLocalCandidate([result](rtc::Candidate c) {
            auto address = c.address();
            if (c.type() == rtc::Candidate::Type::ServerReflexive && c.family() == rtc::Candidate::Family::Ipv4 &&
                address) {
                std::lock_guard lock(result->mutex);
                result->address = *address;
                result->done = true;
                result->cv.notify_all();
            }
        });
        pc.onGatheringStateChange([result](rtc::PeerConnection::GatheringState state) {
            if (state != rtc::PeerConnection::GatheringState::Complete) return;
            std::lock_guard lock(result->mutex);
            result->done = true;
            result->cv.notify_all();
        });
        auto channel = pc.createDataChannel("probe");
        pc.setLocalDescription();
        {
            std::unique_lock lock(result->mutex);
            result->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return result->done; });
        }
        pc.resetCallbacks();
        pc.close();
    } catch (const std::exception& e) {
        FD_WARN("public address detection failed: {}", e.what());
    }
    std::lock_guard lock(result->mutex);
    return result->address;
}

}  // namespace fd::net
