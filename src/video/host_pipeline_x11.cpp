// The video thread of the host on Linux: the X11 screen, in software, through OpenH264. It follows
// the same rules as the Windows one (host_pipeline.cpp): pacing by tokens, a few extra frames after
// the picture stops changing, the rate controller deciding how much may be sent, and the
// resolution lowered in automatic mode when the line is short of bandwidth.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

#include "core/log.h"
#include "video/cpu_image.h"
#include "video/host_pipeline.h"
#ifdef FD_HAVE_NVENC
#include "video/nvenc_codec.h"
#endif
#include "video/openh264_codec.h"
#include "x11/x11_display.h"

namespace fd::video {
namespace {

constexpr int kMinBitrate = 600'000;
constexpr int kMaxBitrate = 60'000'000;
constexpr int kRefineFrames = 8;
constexpr double kReadyTokens = 0.9;
constexpr double kMaxTokens = 1.5;
// Software encoding does not make more than this many pictures a second worth sending.
constexpr int kMaxFps = 60;
// A key frame not confirmed by now is taken for lost, and asking for one is heeded again.
constexpr uint64_t kKeyOnItsWayUs = 1'500'000;

double bitsPerPixel(Quality q) {
    switch (q) {
        case Quality::Smooth: return 0.065;
        case Quality::Sharp: return 0.14;
        case Quality::DataSaver: return 0.05;
        default: return 0.085;
    }
}

std::pair<int, int> scaledSize(int w, int h, int maxHeight) {
    double scale = 1.0;
    if (maxHeight > 0 && h > maxHeight) scale = static_cast<double>(maxHeight) / h;
    if (w * scale > 4096) scale = 4096.0 / w;
    if (h * scale > 2304) scale = 2304.0 / h;
    const int ow = static_cast<int>(w * scale + 0.5) & ~1;
    const int oh = static_cast<int>(h * scale + 0.5) & ~1;
    return {std::max(ow, 64), std::max(oh, 64)};
}

void sleepUs(uint64_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }

std::vector<MonitorInfo> toInfo(const std::vector<x11::Monitor>& monitors) {
    std::vector<MonitorInfo> out;
    for (const auto& m : monitors) {
        MonitorInfo info;
        info.index = m.index;
        info.name = m.name;
        info.device = widen(m.name);
        info.rect = RECT{m.x, m.y, m.x + m.width, m.y + m.height};
        info.primary = m.primary;
        out.push_back(std::move(info));
    }
    return out;
}

}  // namespace

HostPipeline::HostPipeline(StreamSettings settings, Callbacks callbacks)
    : callbacks_(std::move(callbacks)), settings_(settings) {
    thread_ = std::thread([this] { run(); });
}

HostPipeline::~HostPipeline() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void HostPipeline::update(const StreamSettings& s) {
    std::lock_guard lock(mutex_);
    settings_ = s;
    changed_ = true;
}

PipelineStats HostPipeline::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

void HostPipeline::run() {
    std::unique_ptr<x11::Display> display;
    std::unique_ptr<H264Encoder> encoder;
    bool cardFailed = false;  // the graphics card gave up: the processor from here on
    std::vector<x11::Monitor> monitors;
    x11::Monitor monitor;
    Image frame, probe, scaled, yuv;  // the newest picture, the one just taken, and the working copies
    x11::CursorImage cursorImage;
    CursorState cursor;
    uint64_t sentShape = 0;
    StreamSettings s;
    int width = 0, height = 0, fps = 30, bitrate = 0, maxBitrate = 0;
    int autoHeight = 0;
    uint64_t lastEncode = 0, lastRate = 0, lowSince = 0, highSince = 0, retryAt = 0;
    uint64_t monitorsAt = 0;
    uint64_t imageUs = 0;
    double tokens = 1.0;
    uint64_t refilled = steadyUs();
    bool pending = false, haveImage = false;
    int refine = 0, failures = 0, captureFailures = 0;
    int slowSeconds = 0;
    uint64_t statStart = steadyMs();
    int statFrames = 0;
    double encodeMs = -1, captureMs = -1, colourMs = -1;
    uint32_t keySent = 0;  // the latest key frame, for as long as it may still be on its way
    uint64_t keySentAt = 0;
    auto average = [](double& value, double sample) { value = value < 0 ? sample : value * 0.9 + sample * 0.1; };
    s.codec = Codec::H264;  // the only one this side has

    auto rebuildEncoder = [&] {
        int cap = s.maxHeight;
        fps = std::min(s.fps, kMaxFps);
        if (s.quality == Quality::DataSaver) {
            cap = cap ? std::min(cap, 720) : 720;
            fps = std::min(fps, 30);
        } else if (s.quality == Quality::Smooth) {
            cap = cap ? std::min(cap, 1080) : 1080;
        } else if (s.quality == Quality::Auto && autoHeight) {
            cap = cap ? std::min(cap, autoHeight) : autoHeight;
        }
        auto [w, h] = scaledSize(frame.width, frame.height, cap);
        maxBitrate = std::clamp(static_cast<int>(double(w) * h * fps * bitsPerPixel(s.quality)), 1'200'000, kMaxBitrate);
        rate_.setRange(kMinBitrate, maxBitrate);
        bitrate = rate_.bitrate();
        CpuEncoderConfig config;
        config.width = w;
        config.height = h;
        config.fps = fps;
        config.bitrate = bitrate;
        encoder.reset();
#ifdef FD_HAVE_NVENC
        if (!cardFailed) encoder = createNvencEncoder(config);
#endif
        if (!encoder) encoder = CpuH264Encoder::create(config);
        if (!encoder) throw std::runtime_error("the H.264 encoder cannot be started");
        slowSeconds = 0;
        width = w;
        height = h;
        keySent = 0;
        keyRequested_ = true;
        FD_INFO("encoding {}x{}@{} with {} (capture: {})", w, h, fps, encoder->name(), display ? display->captureName() : "?");
    };

    while (!stop_) {
        const uint64_t now = steadyUs();
        try {
            if (changed_.exchange(false)) {
                StreamSettings next;
                {
                    std::lock_guard lock(mutex_);
                    next = settings_;
                }
                const bool monitorChanged = next.monitor != s.monitor;
                if (next.quality != s.quality) {
                    autoHeight = 0;
                    rate_.forget();
                }
                // The settings are sent again for many reasons, and just after every connection: a
                // new encoder, which starts with another large key frame, only if the picture changes.
                const bool different = monitorChanged || next.quality != s.quality || next.maxHeight != s.maxHeight || next.fps != s.fps;
                s = next;
                s.codec = Codec::H264;
                if (monitorChanged) haveImage = false;
                if (different) encoder.reset();
            }
            if (!display) {
                if (now < retryAt) {
                    sleepUs(20000);
                    continue;
                }
                display = x11::Display::open();
                if (!display) throw std::runtime_error("no X server to capture (is DISPLAY set?)");
                haveImage = false;
                cursor = {};
                sentShape = 0;
            }
            if (monitors.empty() || steadyMs() - monitorsAt >= 500) {  // outputs come and go, but not by the millisecond
                monitors = display->monitors();
                monitorsAt = steadyMs();
            }
            if (s.monitor < 0 || s.monitor >= static_cast<int>(monitors.size())) s.monitor = 0;
            if (monitors[s.monitor].width != monitor.width || monitors[s.monitor].height != monitor.height ||
                monitors[s.monitor].x != monitor.x || monitors[s.monitor].y != monitor.y || monitors[s.monitor].name != monitor.name) {
                monitor = monitors[s.monitor];
                haveImage = false;  // another size: start over
                encoder.reset();
                if (callbacks_.monitors) callbacks_.monitors(toInfo(monitors), s.monitor);
            }

            const uint64_t interval = 1000000 / std::max(fps, 1);
            auto refill = [&](uint64_t at) {
                tokens = std::min(kMaxTokens, tokens + static_cast<double>(at - refilled) / interval);
                refilled = at;
            };
            if (pending) {
                refill(steadyUs());
                if (tokens < kReadyTokens)
                    sleepUs(std::min<uint64_t>(static_cast<uint64_t>((kReadyTokens - tokens) * interval) + 50, 20000));
            } else {
                sleepUs(2000);  // nothing is waiting: look again in a moment, not in a tight loop
            }

            // the screen has no news of its own here: a new image is one that differs from the last
            const uint64_t captureStart = steadyUs();
            if (display->capture(monitor, probe)) {
                average(captureMs, (steadyUs() - captureStart) / 1000.0);
                captureFailures = 0;
                if (!haveImage || probe.width != frame.width || probe.height != frame.height ||
                    probe.plane[0] != frame.plane[0]) {
                    std::swap(frame, probe);
                    imageUs = steadyUs();
                    pending = true;
                    haveImage = true;
                    refine = kRefineFrames;
                }
            } else if (++captureFailures > 20) {
                display.reset();  // the connection may be gone
                retryAt = steadyUs() + 1000000;
                monitors.clear();
                continue;
            }

            if (callbacks_.cursor && display && display->cursor(cursorImage)) {
                const int cx = cursorImage.x - monitor.x, cy = cursorImage.y - monitor.y;
                const bool inside = cx >= 0 && cy >= 0 && cx < monitor.width && cy < monitor.height;
                const bool shapeChanged = cursorImage.serial != sentShape;
                if (shapeChanged || cx != cursor.x || cy != cursor.y || inside != cursor.visible) {
                    cursor.visible = inside;
                    cursor.x = cx;
                    cursor.y = cy;
                    if (shapeChanged) {
                        cursor.shapeSerial = cursorImage.serial;
                        cursor.width = cursorImage.width;
                        cursor.height = cursorImage.height;
                        cursor.hotX = cursorImage.hotX;
                        cursor.hotY = cursorImage.hotY;
                        cursor.pixels = cursorImage.pixels;
                        sentShape = cursorImage.serial;
                    }
                    callbacks_.cursor(cursor, shapeChanged);
                }
            }
            if (!haveImage) continue;
            if (!encoder) {
                rebuildEncoder();
                continue;
            }

            const uint64_t t = steadyUs();
            refill(t);
            const bool idleRefresh = !pending && ((refine > 0 && t - imageUs > interval * 3 / 2) || t - lastEncode > 1000000);
            // While the last key frame is still on its way, a request for one is for that one: a
            // second behind it would only hold up everything, input included.
            bool keyDue = keyRequested_;
            if (keyDue && keySent && rate_.feedback()) {
                const uint32_t has = confirmed_;
                if (has == keySent) {
                    keyRequested_ = keyDue = false;  // it has arrived
                    keySent = 0;
                } else if (static_cast<int32_t>(has - keySent) < 0 && t - keySentAt < kKeyOnItsWayUs) {
                    keyDue = false;
                }
            }
            if ((pending || idleRefresh || keyDue) && tokens >= kReadyTokens) {
                const size_t backlog = callbacks_.backlog ? callbacks_.backlog() : 0;
                if (!rate_.maySend(t, backlog)) {
                    if (rate_.feedback())
                        sleepUs(2000);
                    else
                        tokens = 0;
                } else {
                    if (!pending && refine > 0) --refine;
                    const uint64_t stamp = pending ? imageUs : t;
                    const Image* source = &frame;
                    if (frame.width != width || frame.height != height) {
                        scaleBgra(frame, width, height, scaled);
                        source = &scaled;
                    }
                    bgraToI420(source->plane[0].data(), source->stride[0], width, height, yuv);
                    const uint64_t converted = steadyUs();
                    average(colourMs, (converted - t) / 1000.0);
                    std::vector<CpuEncodedFrame> out;
                    if (keyDue) keyRequested_ = false;
                    const bool ok = encoder->encode(yuv, stamp, keyDue, out);
                    average(encodeMs, (steadyUs() - converted) / 1000.0);
                    if (!ok) {
                        if (encoder->hardware()) cardFailed = true;
                        encoder.reset();
                        if (++failures >= 3) throw std::runtime_error("the H.264 encoder fails repeatedly");
                        continue;
                    }
                    for (auto& f : out) {
                        EncodedFrame e;
                        e.data = std::move(f.data);
                        e.keyFrame = f.keyFrame;
                        e.timestampUs = f.timestampUs;
                        if (const uint32_t id = callbacks_.frame(e, width, height, Codec::H264, e.timestampUs)) {
                            rate_.sent(id, e.data.size(), steadyUs());
                            if (e.keyFrame) {
                                keySent = id;
                                keySentAt = t;
                                FD_INFO("key frame of {} KB sent{}, target {} kbit/s", e.data.size() / 1024,
                                        keyDue ? "" : " (a new scene, for the encoder)", bitrate / 1000);
                            }
                        }
                        ++statFrames;
                        failures = 0;
                    }
                    lastEncode = t;
                    pending = false;
                    tokens -= 1;
                }
            }

            // ---- bitrate adaptation ----
            const uint64_t ms = steadyMs();
            rate_.update(steadyUs());
            if (encoder && rate_.bitrate() != bitrate) {
                bitrate = rate_.bitrate();
                encoder->setBitrate(bitrate);
            }
            if (encoder && ms - lastRate >= 500) {
                lastRate = ms;
                if (s.quality == Quality::Auto) {
                    const double bpp = double(bitrate) / (double(width) * height * fps);
                    lowSince = bpp < 0.022 ? (lowSince ? lowSince : ms) : 0;
                    highSince = autoHeight && bpp > 0.07 ? (highSince ? highSince : ms) : 0;
                    if (lowSince && ms - lowSince > 4000 && height > 720) {
                        autoHeight = height > 1440 ? 1440 : height > 1080 ? 1080 : 720;
                        lowSince = 0;
                        encoder.reset();
                    } else if (highSince && ms - highSince > 15000) {
                        autoHeight = autoHeight >= 1440 ? 0 : autoHeight >= 1080 ? 1440 : 1080;
                        highSince = 0;
                        encoder.reset();
                    }
                }
            }
            if (ms - statStart >= 1000 && encoder) {
                std::lock_guard lock(mutex_);
                stats_ = {encoder->name(), display ? display->captureName() : "?", encoder->hardware(), width, height, fps, bitrate / 1000,
                          std::max(encodeMs, 0.0), statFrames * 1000.0 / (ms - statStart), captureMs, colourMs};
                statStart = ms;
                statFrames = 0;
                slowSeconds = encodeMs + colourMs > 850.0 / fps ? slowSeconds + 1 : 0;
                if (slowSeconds >= 3) {
                    FD_WARN("encoding takes {:.1f} ms a picture: the computer cannot keep up with {} per second", encodeMs + colourMs, fps);
                    slowSeconds = 0;
                }
            }
        } catch (const std::exception& e) {
            FD_ERROR("video pipeline: {}", e.what());
            if (callbacks_.error) callbacks_.error(e.what());
            display.reset();
            encoder.reset();
            retryAt = steadyUs() + 1000000;
            failures = 0;
            monitors.clear();
        }
    }
}

}  // namespace fd::video
