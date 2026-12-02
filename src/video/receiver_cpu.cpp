// The Linux side of the video receiver: pictures are decoded in software by OpenH264 and kept as
// BGRA in memory for the window to draw.
#include <algorithm>
#include <chrono>

#include "core/log.h"
#include "video/openh264_codec.h"
#include "video/receiver.h"

namespace fd::video {

void VideoReceiver::setOutput(std::function<void()> frameReady) {
    {
        std::lock_guard lock(outputMutex_);
        frameReady_ = std::move(frameReady);
        ++outputGeneration_;
    }
    reset();
}

void VideoReceiver::clearOutput() {
    {
        std::lock_guard lock(outputMutex_);
        frameReady_ = nullptr;
        ++outputGeneration_;
    }
    std::lock_guard front(frontMutex_);
    front_ = {};
    haveFront_ = false;
}

bool VideoReceiver::withFrame(const std::function<void(const Image&)>& use) {
    std::lock_guard lock(frontMutex_);
    if (!haveFront_) return false;
    use(front_);
    return true;
}

void VideoReceiver::run() {
    std::unique_ptr<CpuH264Decoder> decoder;
    Image decoded;
    uint64_t generation = 0;
    int width = 0, height = 0;
    Codec codec = Codec::H264;
    uint64_t statStart = steadyMs(), statBytes = 0, decodedCount = 0, total = 0;
    double decodeMs = 0, latency = -1;

    while (!stop_) {
        Frame frame;
        bool have = false, wantKey = false;
        {
            std::unique_lock lock(mutex_);
            have = !restart_ && takeNext(frame);
            if (!have) cv_.wait_for(lock, std::chrono::milliseconds(20));
            if (restart_) {
                restart_ = false;
                decoder.reset();
            }
            if (!have) have = takeNext(frame);
            const uint64_t now = steadyMs();
            if (needKey_ && !have && now - lastKeyRequest_ > kKeyRequestIntervalMs) {
                lastKeyRequest_ = now;
                wantKey = true;
            }
        }
        if (wantKey && requestKey_) requestKey_();
        while (have && !stop_) {
            bool active;
            {
                std::lock_guard lock(outputMutex_);
                active = frameReady_ != nullptr;
                if (generation != outputGeneration_) {
                    generation = outputGeneration_;
                    decoder.reset();
                }
            }
            if (active) {
                const auto& h = frame.header;
                if (static_cast<Codec>(h.codec) != Codec::H264) {
                    // this side only decodes H.264 (a viewer that says so is not sent anything else)
                    std::lock_guard lock(mutex_);
                    needKey_ = true;
                    break;
                }
                if (!decoder || h.width != width || h.height != height) {
                    if (!(h.flags & kVideoKeyFrame)) {
                        std::lock_guard lock(mutex_);
                        needKey_ = true;
                        break;
                    }
                    width = h.width;
                    height = h.height;
                    codec = Codec::H264;
                    decoder = CpuH264Decoder::create();
                    if (!decoder) {
                        FD_ERROR("video decoding: the H.264 decoder cannot be started");
                        std::lock_guard lock(mutex_);
                        needKey_ = true;
                        break;
                    }
                }
                const uint64_t start = steadyUs();
                bool failed = false;
                const bool got = decoder->decode(frame.data.data(), frame.data.size(), decoded, failed);
                const double ms = (steadyUs() - start) / 1000.0;
                decodeMs = decodeMs == 0 ? ms : decodeMs * 0.9 + ms * 0.1;
                if (failed) {
                    decoder.reset();
                    std::lock_guard lock(mutex_);
                    needKey_ = true;
                    break;
                }
                if (got) {
                    {
                        std::lock_guard front(frontMutex_);
                        std::swap(front_, decoded);  // the old picture's memory is used for the next one
                        haveFront_ = true;
                    }
                    ++decodedCount;
                    ++total;
                    if (haveOffset_) {
                        const double l =
                            (static_cast<int64_t>(steadyUs()) + clockOffset_ - static_cast<int64_t>(h.captureUs)) / 1000.0;
                        if (l >= 0 && l < 60000) latency = latency < 0 ? l : latency * 0.9 + l * 0.1;
                    }
                    std::function<void()> ready;
                    {
                        std::lock_guard lock(outputMutex_);
                        ready = frameReady_;
                    }
                    if (ready) ready();
                }
            }
            std::lock_guard lock(mutex_);
            have = takeNext(frame);
        }
        const uint64_t now = steadyMs();
        if (now - statStart >= 1000) {
            std::lock_guard lock(mutex_);
            const double seconds = (now - statStart) / 1000.0;
            stats_.width = width;
            stats_.height = height;
            stats_.codec = codec;
            stats_.fps = decodedCount / seconds;
            stats_.kbps = (bytes_ - statBytes) * 8.0 / 1000.0 / seconds;
            stats_.decodeMs = decodeMs;
            stats_.latencyMs = latency;
            stats_.framesDecoded = total;
            stats_.hardwareDecoder = false;
            statBytes = bytes_;
            statStart = now;
            decodedCount = 0;
        }
    }
}

}  // namespace fd::video
