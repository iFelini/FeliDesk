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
    }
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
    bool whole = false;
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
            whole = true;
        }
    }
    cv_.notify_all();
    if (whole && arrived_) arrived_(h.frameId, h.captureUs);
}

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
