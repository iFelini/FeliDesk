// The Linux side of the video receiver: pictures are decoded in software by OpenH264 and kept as
// BGRA in memory for the window to draw. Nothing here may let pictures pile up: a picture that has
// newer ones behind it is decoded only because they build on it, the window draws without holding
// up the decoder, and the sender is told to wait while frames queue (see VideoReceiver::push).
#include <algorithm>
#include <chrono>

#include "core/log.h"
#include "video/openh264_codec.h"
#include "video/receiver.h"

namespace fd::video {

namespace {
// While catching up, a picture is still shown this often, so that the window never looks stuck.
constexpr uint64_t kShowAtLeastUs = 100'000;
constexpr uint64_t kStaleUs = 1'000'000;  // an average older than this is not carried on

void average(double& value, double sample) { value = value < 0 ? sample : value * 0.9 + sample * 0.1; }
}  // namespace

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
    front_.reset();
}

bool VideoReceiver::withFrame(const std::function<void(const Image&)>& use) {
    std::shared_ptr<const Image> picture;
    {
        std::lock_guard lock(frontMutex_);
        picture = front_;
    }
    if (!picture) return false;
    use(*picture);
    return true;
}

void VideoReceiver::shown(const PictureTimes& picture) {
    const uint64_t now = steadyUs();
    std::lock_guard lock(timesMutex_);
    if (!picture.decodedUs || picture.frame == shownFrame_) return;  // drawn again, not a new picture
    shownFrame_ = picture.frame;
    ++shownCount_;
    if (now - shownAtUs_ > kStaleUs) times_.drawMs = times_.totalMs = -1;
    shownAtUs_ = now;
    average(times_.drawMs, (now - picture.decodedUs) / 1000.0);
    if (haveOffset_) {
        const double total = (static_cast<int64_t>(now) + clockOffset_ - static_cast<int64_t>(picture.captureUs)) / 1000.0;
        if (total >= 0 && total < 60000) average(times_.totalMs, total);
    }
}

void VideoReceiver::hostTimings(double captureMs, double colourMs, double encodeMs) {
    std::lock_guard lock(timesMutex_);
    times_.hostCaptureMs = captureMs;
    times_.hostColourMs = colourMs;
    times_.hostEncodeMs = encodeMs;
}

void VideoReceiver::run() {
    std::unique_ptr<CpuH264Decoder> decoder;
    std::shared_ptr<Image> spare, previous;  // to write the next picture into, once the window has let go
    uint64_t generation = 0;
    int width = 0, height = 0;
    Codec codec = Codec::H264;
    uint64_t statStart = steadyMs(), statBytes = 0, decodedCount = 0, total = 0, skipped = 0, lastPicture = 0, logged = steadyMs();
    double decodeMs = -1, colourMs = -1, latency = -1, arrival = -1, queue = -1;
    uint64_t startedMs = steadyMs();  // how long a connection takes to show its first picture
    int keysAsked = 0;
    bool firstShown = false;
    uint64_t lastDecoded = 0;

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
                latency = arrival = queue = -1;
                startedMs = steadyMs();
                keysAsked = 0;
                firstShown = false;
            }
            if (!have) have = takeNext(frame);
            if (!have) wantKey = keyWanted(steadyMs());
        }
        if (wantKey && requestKey_) {
            ++keysAsked;
            FD_INFO("video: asking for a key frame");
            requestKey_();
        }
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
                bool behind;
                {
                    std::lock_guard lock(mutex_);
                    behind = readyAhead() > 0;
                }
                const uint64_t start = steadyUs();
                const bool picture = !behind || start - lastPicture >= kShowAtLeastUs;
                if (!spare || spare.use_count() > 1) spare = std::make_shared<Image>();  // the window still reads it
                bool failed = false;
                double colours = 0;
                const bool got = decoder->decode(frame.data.data(), frame.data.size(), *spare, failed, picture, &colours);
                const uint64_t end = steadyUs();
                if (failed) {
                    decoder.reset();
                    std::lock_guard lock(mutex_);
                    needKey_ = true;
                    break;
                }
                if (got) {
                    // after a quiet spell the averages of before say nothing of the delay now
                    if (end - lastDecoded > kStaleUs) decodeMs = colourMs = latency = arrival = queue = -1;
                    lastDecoded = end;
                    average(decodeMs, (end - start) / 1000.0 - colours);
                    average(queue, (start - std::min(start, frame.completedUs)) / 1000.0);
                    ++decodedCount;
                    ++total;
                    if (haveOffset_) {
                        const int64_t offset = clockOffset_;
                        const double l = (static_cast<int64_t>(end) + offset - static_cast<int64_t>(h.captureUs)) / 1000.0;
                        if (l >= 0 && l < 60000) average(latency, l);
                        const double a = (static_cast<int64_t>(frame.completedUs) + offset - static_cast<int64_t>(h.captureUs)) / 1000.0;
                        if (a >= 0 && a < 60000) average(arrival, a);
                    }
                }
                if (got && picture) {
                    average(colourMs, colours);
                    lastPicture = start;
                    spare->times = {h.frameId, h.captureUs, frame.completedUs, end};
                    {
                        std::lock_guard front(frontMutex_);
                        previous = std::move(front_);
                        front_ = std::move(spare);
                    }
                    spare = std::move(previous);  // the old picture's memory is used for the next one
                    std::function<void()> ready;
                    {
                        std::lock_guard lock(outputMutex_);
                        ready = frameReady_;
                    }
                    if (ready) ready();
                    if (!firstShown) {
                        firstShown = true;
                        FD_INFO("video: first picture {} ms after the session started ({}x{}, {} key frames asked for)",
                                steadyMs() - startedMs, width, height, keysAsked);
                    }
                } else if (got) {
                    ++skipped;
                }
            }
            acknowledge(frame.header.frameId, frame.header.captureUs);
            std::lock_guard lock(mutex_);
            have = takeNext(frame);
        }
        const uint64_t now = steadyMs();
        if (now - statStart >= 1000) {
            ReceiverStats delays;
            {
                std::lock_guard lock(timesMutex_);
                times_.shownFps = shownCount_ * 1000.0 / (now - statStart);
                shownCount_ = 0;
                delays = times_;
            }
            ReceiverStats report;
            {
                std::lock_guard lock(mutex_);
                const double seconds = (now - statStart) / 1000.0;
                report = delays;
                report.width = width;
                report.height = height;
                report.codec = codec;
                report.fps = decodedCount / seconds;
                report.kbps = (bytes_ - statBytes) * 8.0 / 1000.0 / seconds;
                report.decodeMs = std::max(decodeMs, 0.0);
                report.colourMs = colourMs;
                report.queueMs = queue;
                report.arrivalMs = arrival;
                report.latencyMs = latency;
                report.framesDecoded = total;
                report.framesSkipped = skipped;
                report.framesLost = lost_;
                report.hardwareDecoder = false;
                stats_ = report;
                statBytes = bytes_;
            }
            // in the log as well, for whoever has to find out where a delay comes from
            if (now - logged >= 5000 && report.fps > 0.5) {
                logged = now;
                FD_INFO("delay (ms): capture to arrived {:.1f}, waiting {:.1f}, decoding {:.1f}, colours {:.1f}, drawing {:.1f}, "
                        "capture to screen {:.1f}; host capture {:.1f}, colours {:.1f}, encoding {:.1f}; {:.0f} decoded and {:.0f} shown "
                        "per second, {} skipped, {} lost, {:.0f} kbit/s {}x{}",
                        report.arrivalMs, report.queueMs, report.decodeMs, report.colourMs, report.drawMs, report.totalMs,
                        report.hostCaptureMs, report.hostColourMs, report.hostEncodeMs, report.fps, report.shownFps, report.framesSkipped,
                        report.framesLost, report.kbps, report.width, report.height);
            }
            statStart = now;
            decodedCount = 0;
        }
    }
}

}  // namespace fd::video
