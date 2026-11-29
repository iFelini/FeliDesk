#include "video/host_pipeline.h"

#include <objbase.h>

#include <algorithm>

#include "core/log.h"

namespace fd::video {
namespace {

constexpr int kMinBitrate = 600'000;
constexpr int kMaxBitrate = 60'000'000;
constexpr int kRefineFrames = 8;

double bitsPerPixel(Quality q) {
    switch (q) {
        case Quality::Smooth: return 0.065;
        case Quality::Sharp: return 0.14;
        case Quality::DataSaver: return 0.05;
        default: return 0.085;
    }
}

// Output size for the requested cap, keeping the aspect ratio and even dimensions.
std::pair<int, int> scaledSize(int w, int h, int maxHeight) {
    double scale = 1.0;
    if (maxHeight > 0 && h > maxHeight) scale = static_cast<double>(maxHeight) / h;
    if (w * scale > 4096) scale = 4096.0 / w;
    if (h * scale > 2304) scale = 2304.0 / h;
    int ow = static_cast<int>(w * scale + 0.5) & ~1;
    int oh = static_cast<int>(h * scale + 0.5) & ~1;
    return {std::max(ow, 64), std::max(oh, 64)};
}

class HighResTimer {
public:
    HighResTimer() {
        handle_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    ~HighResTimer() {
        if (handle_) CloseHandle(handle_);
    }
    void sleepUs(uint64_t us) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(us) * 10;
        if (handle_ && SetWaitableTimer(handle_, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(handle_, 100);
        else
            Sleep(static_cast<DWORD>(us / 1000));
    }

private:
    HANDLE handle_ = nullptr;
};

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
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    // Capture and injected input must use physical pixels.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Keep the display awake while somebody is watching it.
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

    HighResTimer timer;
    std::unique_ptr<ScreenCapture> capture;
    std::unique_ptr<Converter> converter;
    std::unique_ptr<VideoEncoder> encoder;
    std::vector<ComPtr<ID3D11Texture2D>> ring;
    size_t ringNext = 0;
    CursorWatcher cursorWatcher;
    CursorState cursor;
    uint64_t sentShape = 0;
    StreamSettings s;
    int width = 0, height = 0, fps = 60, bitrate = 0, maxBitrate = 0;
    int autoHeight = 0;  // temporary resolution reduction in automatic mode
    uint64_t due = 0, lastEncode = 0, lastRate = 0, holdUntil = 0, lowSince = 0, highSince = 0, retryAt = 0;
    bool pending = false, haveImage = false, forceGdi = false;
    int refine = 0, failures = 0, captureFailures = 0;
    uint64_t statStart = steadyMs();
    int statFrames = 0;
    double encodeMs = 0;

    auto rebuildEncoder = [&] {
        const bool swapped = capture->rotation() == 90 || capture->rotation() == 270;
        D3D11_TEXTURE2D_DESC desc{};
        capture->texture()->GetDesc(&desc);
        const int sw = static_cast<int>(swapped ? desc.Height : desc.Width);
        const int sh = static_cast<int>(swapped ? desc.Width : desc.Height);
        int cap = s.maxHeight;
        fps = s.fps;
        if (s.quality == Quality::DataSaver) {
            cap = cap ? std::min(cap, 720) : 720;
            fps = std::min(fps, 30);
        } else if (s.quality == Quality::Smooth) {
            cap = cap ? std::min(cap, 1080) : 1080;
        } else if (s.quality == Quality::Auto && autoHeight) {
            cap = cap ? std::min(cap, autoHeight) : autoHeight;
        }
        auto [w, h] = scaledSize(sw, sh, cap);
        maxBitrate = std::clamp(static_cast<int>(double(w) * h * fps * bitsPerPixel(s.quality)), 1'200'000,
                                kMaxBitrate);
        bitrate = bitrate ? std::clamp(bitrate, kMinBitrate, maxBitrate) : std::min(maxBitrate, maxBitrate * 3 / 4);
        EncoderConfig config;
        config.codec = s.codec;
        config.width = w;
        config.height = h;
        config.fps = fps;
        config.bitrate = bitrate;
        config.allowHardware = s.allowHardware;
        encoder.reset();
        try {
            encoder = VideoEncoder::create(capture->device(), config);
        } catch (const std::exception& e) {
            if (config.codec == Codec::H264) throw;
            FD_WARN("falling back to H.264: {}", e.what());
            config.codec = s.codec = Codec::H264;
            encoder = VideoEncoder::create(capture->device(), config);
        }
        width = w;
        height = h;
        ring.clear();
        for (int i = 0; i < 6; ++i)
            ring.push_back(createTexture(capture->device().device.Get(), w, h, DXGI_FORMAT_NV12,
                                         D3D11_BIND_RENDER_TARGET));
        converter = std::make_unique<Converter>(capture->device());
        keyRequested_ = true;
        FD_INFO("encoding {}x{}@{} with {} (capture: {})", w, h, fps, encoder->name(), capture->backend());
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
                const bool monitorChanged = next.monitor != s.monitor || next.forceGdi != s.forceGdi;
                if (next.quality != s.quality) autoHeight = bitrate = 0;
                s = next;
                if (monitorChanged) capture.reset();
                encoder.reset();
            }
            if (!capture) {
                if (now < retryAt) {
                    timer.sleepUs(20000);
                    continue;
                }
                const auto monitors = enumerateMonitors();
                if (monitors.empty()) throw std::runtime_error("no monitor available");
                if (s.monitor < 0 || s.monitor >= static_cast<int>(monitors.size())) s.monitor = 0;
                capture = ScreenCapture::create(monitors[s.monitor], forceGdi || s.forceGdi);
                haveImage = false;
                encoder.reset();
                cursor = {};
                sentShape = 0;
                if (callbacks_.monitors) callbacks_.monitors(monitors, s.monitor);
            }

            // pacing: never encode faster than the target frame rate
            if (pending && now < due) {
                timer.sleepUs(std::min<uint64_t>(due - now, 20000));
            }
            const CaptureResult r = capture->acquire(pending ? 0 : 4);
            if (r == CaptureResult::Lost) {
                // resolution change, secure desktop, driver reset: start over shortly
                capture.reset();
                retryAt = steadyUs() + 300000;
                if (++captureFailures > 40) forceGdi = true;
                continue;
            }
            if (r == CaptureResult::NewImage) {
                pending = true;
                haveImage = true;
                refine = kRefineFrames;
                captureFailures = 0;
            }

            if (cursorWatcher.poll(capture->monitor(), cursor) && callbacks_.cursor) {
                const bool shape = cursor.shapeSerial != sentShape;
                sentShape = cursor.shapeSerial;
                callbacks_.cursor(cursor, shape);
            }
            if (!haveImage) continue;
            if (!encoder) rebuildEncoder();

            const uint64_t t = steadyUs();
            const uint64_t interval = 1000000 / fps;
            // After motion stops, a few extra frames sharpen the picture; afterwards a
            // slow heartbeat lets the viewer detect losses.
            const bool idleRefresh = !pending && ((refine > 0 && t >= due) || t - lastEncode > 1000000);
            if ((pending || idleRefresh || keyRequested_) && t >= due) {
                const size_t backlog = callbacks_.backlog ? callbacks_.backlog() : 0;
                const size_t limit = std::max<size_t>(256 * 1024, static_cast<size_t>(bitrate) / 8 / 6);
                if (backlog > limit) {
                    lossReported_ = true;  // network cannot keep up: skip this frame
                    due = t + interval;
                } else {
                    if (!pending && refine > 0) --refine;
                    auto& target = ring[ringNext++ % ring.size()];
                    converter->toNv12(capture->texture(), target.Get(), capture->rotation());
                    std::vector<EncodedFrame> frames;
                    const bool key = keyRequested_.exchange(false);
                    const bool ok = encoder->encode(target.Get(), t, key, frames);
                    const double ms = (steadyUs() - t) / 1000.0;
                    encodeMs = encodeMs == 0 ? ms : encodeMs * 0.9 + ms * 0.1;
                    if (!ok) {
                        encoder.reset();
                        if (++failures >= 3) {
                            FD_WARN("hardware encoder failing repeatedly, switching to software");
                            s.allowHardware = false;
                            s.codec = Codec::H264;
                        }
                        continue;
                    }
                    for (const auto& f : frames) {
                        callbacks_.frame(f, width, height, s.codec, f.timestampUs);
                        ++statFrames;
                        failures = 0;
                    }
                    lastEncode = t;
                    pending = false;
                    due = (due + interval > t) ? due + interval : t + interval;
                }
            } else if (!pending) {
                if (refine > 0 && due > t) timer.sleepUs(std::min<uint64_t>(due - t, 2000));
            }

            // ---- bitrate adaptation ----
            const uint64_t ms = steadyMs();
            if (ms - lastRate >= 500) {
                lastRate = ms;
                const int before = bitrate;
                if (lossReported_.exchange(false)) {
                    bitrate = std::max(kMinBitrate, bitrate * 3 / 4);
                    holdUntil = ms + 2000;
                } else if (ms > holdUntil) {
                    bitrate = std::min(maxBitrate, bitrate + bitrate / 12 + 100'000);
                }
                if (bitrate != before) encoder->setBitrate(bitrate);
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
                stats_ = {encoder->name(), capture->backend(), encoder->hardware(), width, height, fps, bitrate / 1000,
                          encodeMs, statFrames * 1000.0 / (ms - statStart)};
                statStart = ms;
                statFrames = 0;
            }
        } catch (const std::exception& e) {
            FD_ERROR("video pipeline: {}", e.what());
            if (callbacks_.error) callbacks_.error(e.what());
            capture.reset();
            encoder.reset();
            retryAt = steadyUs() + 1000000;
            if (++captureFailures > 3) forceGdi = true;
        }
    }
    encoder.reset();
    SetThreadExecutionState(ES_CONTINUOUS);
    CoUninitialize();
}

}  // namespace fd::video
