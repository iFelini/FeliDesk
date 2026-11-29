// How fast video may be sent. A viewer that says which frames have reached it lets the host
// keep only a little video on its way, so that a busy screen or a slow line costs picture
// quality and frames, never seconds of delay: what cannot be sent soon is not encoded at all.
// With an older viewer, which says nothing, only the local send queue and its reports of
// losses are there to go by.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

namespace fd::video {

// Every method may be called from any thread. Times are in microseconds (steadyUs).
class RateController {
public:
    // The bitrates that make sense for the picture being encoded. The first call, and the first
    // after forget(), starts below the maximum; later ones keep the rate inside the new range.
    void setRange(int minimum, int maximum);
    void forget();
    int bitrate() const;
    bool feedback() const;  // the viewer says what reaches it

    // Whether a frame may be encoded and sent now; `queued` are the bytes still waiting here.
    bool maySend(uint64_t now, size_t queued);
    void sent(uint32_t frame, size_t bytes, uint64_t now);
    void received(uint32_t frame, uint64_t now);  // everything up to this frame has arrived
    void lost();                                   // the viewer misses something
    // The round trip of a ping is this much longer than at its best: with a silent viewer, the
    // only sign that data queues along the way.
    void slowPing(int extraMs);
    // Adapts the bitrate to what was learnt; true if it changed.
    bool update(uint64_t now);

private:
    struct Frame {
        uint32_t id;
        size_t bytes;
        uint64_t at;
    };
    uint64_t base() const;  // the round trip of a frame when nothing queues
    size_t window() const;  // bytes that may be on their way

    mutable std::mutex mutex_;
    int minimum_ = 600'000, maximum_ = 600'000, rate_ = 0;
    int ceiling_ = 0;  // the rate at which the path last filled up
    bool feedback_ = false, loss_ = false;

    std::deque<Frame> flight_;
    size_t flying_ = 0;  // their bytes
    std::deque<std::pair<uint64_t, size_t>> arrived_;  // when, how much: the latest second
    uint64_t base_[2] = {UINT64_MAX, UINT64_MAX};      // the lowest in this period and the one before
    uint64_t baseSince_ = 0;
    uint64_t delay_ = UINT64_MAX;  // the least a frame waited in queues since the last update
    size_t offered_ = 0;           // bytes sent since the last update
    uint64_t fastest_[2] = {0, 0};  // the highest rate that got through, bits per second
    uint64_t fastestSince_ = 0;
    bool drain_ = false;  // silent viewer, very slow pings
    uint64_t updated_ = 0, cut_ = 0, calmFrom_ = 0;
};

}  // namespace fd::video
