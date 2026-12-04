#include "video/receiver.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "core/log.h"

namespace fd::video {

VideoReceiver::VideoReceiver(std::function<void()> requestKeyFrame, std::function<void()> reportLoss,
                             std::function<void(uint32_t, uint64_t)> arrived)
    : requestKey_(std::move(requestKeyFrame)), reportLoss_(std::move(reportLoss)), arrived_(std::move(arrived)) {
    thread_ = std::thread([this] { run(); });
}

VideoReceiver::~VideoReceiver() {
    stop_ = true;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void VideoReceiver::reset() {
    {
        std::lock_guard lock(mutex_);
        frames_.clear();
        needKey_ = true;
        delivered_ = false;
        restart_ = true;
        lastKeyRequest_ = 0;
        startedMs_ = steadyMs();
        keyPartMs_ = 0;
        otherFrames_ = false;
        keyAsks_ = 0;
    }
#ifndef _WIN32
    {
        std::lock_guard lock(ackMutex_);
        ackedAny_ = false;  // a new connection numbers its frames anew
    }
#endif
    cv_.notify_all();
}

void VideoReceiver::setClockOffset(int64_t offsetUs) {
    clockOffset_ = offsetUs;
    haveOffset_ = true;
}

void VideoReceiver::push(const uint8_t* data, size_t size) {
    if (size < sizeof(VideoChunkHeader)) return;
    VideoChunkHeader h;
    memcpy(&h, data, sizeof h);
    const size_t payload = size - sizeof h;
    if (h.magic != 'V' || h.chunks == 0 || h.chunk >= h.chunks || h.frameBytes == 0 || h.frameBytes > kMaxFrameBytes ||
        h.chunks != (h.frameBytes + kVideoChunkPayload - 1) / kVideoChunkPayload || h.width == 0 || h.height == 0 ||
        h.width > 8192 || h.height > 8192 || h.codec > 1)
        return;
    const size_t offset = static_cast<size_t>(h.chunk) * kVideoChunkPayload;
    if (payload != std::min(kVideoChunkPayload, h.frameBytes - offset)) return;
    bool whole = false, confirm = true;
    {
        std::lock_guard lock(mutex_);
        bytes_ += size;
        if (delivered_ && static_cast<int32_t>(h.frameId - lastDelivered_) <= 0) return;  // too late
        if (!frames_.contains(h.frameId)) {
            size_t waiting = h.frameBytes;
            for (const auto& [_, other] : frames_) waiting += other.data.size();
            // frames that never complete: let them all go and start again from a key frame
            if (frames_.size() >= kMaxPendingFrames || waiting > kMaxPendingBytes) {
                frames_.clear();
                needKey_ = true;
                ++lost_;
            }
        }
        Frame& f = frames_[h.frameId];
        if (f.have.empty()) {
            f.header = h;
            f.data.resize(h.frameBytes);
            f.have.assign(h.chunks, false);
        }
        if (f.header.frameBytes != h.frameBytes || f.have[h.chunk]) return;
        memcpy(f.data.data() + offset, data + sizeof h, payload);
        f.have[h.chunk] = true;
        if (++f.received == h.chunks) {
            f.completedMs = steadyMs();
            f.completedUs = steadyUs();
            whole = true;
            if (needKey_ && !(h.flags & kVideoKeyFrame)) otherFrames_ = true;
#ifndef _WIN32
            // The sender paces itself on these confirmations. While decoding keeps up a frame is
            // confirmed as it arrives; once frames pile up it is confirmed only when it has been
            // decoded, so that the sender waits instead of making the pile (and the delay) grow.
            confirm = readyAhead() <= 1;
#endif
        }
        if (h.flags & kVideoKeyFrame) keyPartMs_ = whole ? 0 : steadyMs();
    }
    cv_.notify_all();
#ifdef _WIN32
    if (whole && confirm && arrived_) arrived_(h.frameId, h.captureUs);
#else
    if (whole && confirm) acknowledge(h.frameId, h.captureUs);
#endif
}

bool VideoReceiver::keyWanted(uint64_t now) {
    if (!needKey_) {
        keyAsks_ = 0;
        return false;
    }
    if (keyPartMs_ && now - keyPartMs_ < kKeyArrivingMs) return false;  // one is on its way
    // At the start the sender makes one by itself: it gets time to arrive, unless frames that are
    // no key frames show that it is not coming.
    if (!otherFrames_ && !keyPartMs_ && now - startedMs_ < kKeyGraceMs) return false;
    // each time in vain, the next wait is longer: a line that slow needs no more to carry
    if (now - lastKeyRequest_ <= kKeyRequestIntervalMs << std::min(keyAsks_, 2)) return false;
    lastKeyRequest_ = now;
    ++keyAsks_;
    return true;
}

#ifndef _WIN32
int VideoReceiver::readyAhead() const {
    if (needKey_) return 0;  // nothing waits for the decoder: it waits for the network
    int count = 0;
    for (uint32_t id = expected_;; ++id) {
        const auto it = frames_.find(id);
        if (it == frames_.end() || !it->second.complete()) return count;
        ++count;
    }
}

void VideoReceiver::acknowledge(uint32_t frame, uint64_t captureUs) {
    if (!arrived_) return;
    {
        std::lock_guard lock(ackMutex_);
        if (ackedAny_ && static_cast<int32_t>(frame - acked_) <= 0) return;
        acked_ = frame;
        ackedAny_ = true;
    }
    arrived_(frame, captureUs);
}
#endif

// Called with mutex_ held. Picks the next decodable frame, if any.
bool VideoReceiver::takeNext(Frame& out) {
    const uint64_t now = steadyMs();
    auto deliver = [&](std::map<uint32_t, Frame>::iterator it) {
        out = std::move(it->second);
        lastDelivered_ = it->first;
        expected_ = it->first + 1;
        delivered_ = true;
        frames_.erase(frames_.begin(), std::next(it));
        return true;
    };
    if (!needKey_) {
        auto it = frames_.find(expected_);
        if (it != frames_.end() && it->second.complete()) return deliver(it);
        // a later complete frame has been waiting too long: the missing one is gone
        for (auto j = frames_.upper_bound(expected_); j != frames_.end(); ++j) {
            if (!j->second.complete()) continue;
            if (j->second.header.flags & kVideoKeyFrame) return deliver(j);
            if (now - j->second.completedMs > kGapTimeoutMs) {
                needKey_ = true;
                ++lost_;
                if (reportLoss_) reportLoss_();
            }
            break;
        }
        if (!needKey_) return false;
    }
    for (auto it = frames_.begin(); it != frames_.end(); ++it)
        if (it->second.complete() && (it->second.header.flags & kVideoKeyFrame)) {
            needKey_ = false;
            return deliver(it);
        }
    return false;
}

size_t VideoReceiver::waitingBytes() {
    std::lock_guard lock(mutex_);
    size_t waiting = 0;
    for (const auto& [_, f] : frames_) waiting += f.data.size();
    return waiting;
}

ReceiverStats VideoReceiver::stats() {
    std::lock_guard lock(mutex_);
    ReceiverStats s = stats_;
    s.framesLost = lost_;
    return s;
}

}  // namespace fd::video
