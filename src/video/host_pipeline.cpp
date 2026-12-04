#include "video/host_pipeline.h"

#include <objbase.h>

#include "video/capture.h"
#include "video/convert.h"
#include "video/encoder.h"
#include <algorithm>
#include <cmath>

#include "core/log.h"

namespace fd::video {
namespace {

constexpr int kMinBitrate = 600'000;
constexpr int kMaxBitrate = 60'000'000;
constexpr int kRefineFrames = 8;
// Pacing: one encoding "token" accrues per frame interval. A frame may start slightly early
// (kReadyTokens) so a source running at the target rate is never held back by jitter, and the
// bucket keeps at most half a frame of credit, so the average never exceeds the target.
constexpr double kReadyTokens = 0.9;
constexpr double kMaxTokens = 1.5;
// H.264 level 5.2, the highest that hardware decoders generally accept (macroblocks/s).
constexpr int kH264MaxMacroblockRate = 2'073'600;
// A key frame not confirmed by now is taken for lost, and asking for one is heeded again.
constexpr uint64_t kKeyOnItsWayUs = 1'500'000;

// Refresh rate of a monitor; 60 if unknown.
int refreshRate(const std::wstring& device) {
    DEVMODEW mode{};
    mode.dmSize = sizeof mode;
    if (EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
        return static_cast<int>(mode.dmDisplayFrequency);
    return 60;
}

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
    std::unique_ptr<GpuHurry> hurry;  // for as long as somebody is watching
    std::unique_ptr<ScreenCapture> capture;
    std::unique_ptr<Converter> converter;
    std::unique_ptr<VideoEncoder> encoder;
    std::vector<ComPtr<ID3D11Texture2D>> ring;
    size_t ringNext = 0;
    CursorWatcher cursorWatcher;
    CursorState cursor;
    uint64_t sentShape = 0;
    StreamSettings s;
    int width = 0, height = 0, fps = 60, bitrate = 0, maxBitrate = 0;  // bitrate: the encoder's
    int autoHeight = 0;  // temporary resolution reduction in automatic mode
    uint64_t lastEncode = 0, lastRate = 0, lowSince = 0, highSince = 0, retryAt = 0;
    uint64_t imageUs = 0;  // when the newest desktop image was acquired
    double tokens = 1.0;
    uint64_t refilled = steadyUs();
    bool pending = false, haveImage = false, forceGdi = false;
    int refine = 0, failures = 0, captureFailures = 0;
    int fpsLimit = 0;  // set when this computer cannot sustain more than 60 frames per second
    int slowSeconds = 0;
    bool shortOfBandwidth = false;  // the limit above is only because of the network
    uint64_t statStart = steadyMs();
    int statFrames = 0;
    double encodeMs = 0;
    uint32_t keySent = 0;  // the latest key frame, for as long as it may still be on its way
    uint64_t keySentAt = 0;
    StreamSettings asked;  // as last told: `s` may differ from it after a fallback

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
        // More than 60 frames per second only where it can be real: not above the monitor's
        // refresh rate, within what H.264 decoders accept, and only with a GPU encoder.
        if (fps > 60) {
            fps = std::min(fps, std::max(60, refreshRate(capture->monitor().device)));
            if (s.codec == Codec::H264)
                fps = std::min(fps, std::max(60, kH264MaxMacroblockRate / (((w + 15) / 16) * ((h + 15) / 16))));
            if (fpsLimit) fps = std::min(fps, fpsLimit);
            if (!s.allowHardware) fps = 60;
        }
        auto budget = [&](int rate) {
            // consecutive frames resemble each other more at high rates: less than linear
            const double effective = rate <= 60 ? rate : 60 * std::pow(rate / 60.0, 0.65);
            return std::clamp(static_cast<int>(double(w) * h * effective * bitsPerPixel(s.quality)), 1'200'000,
                              kMaxBitrate);
        };
        maxBitrate = budget(fps);
        rate_.setRange(kMinBitrate, maxBitrate);
        bitrate = rate_.bitrate();
        EncoderConfig config;
        config.codec = s.codec;
        config.width = w;
        config.height = h;
        config.fps = fps;
        config.bitrate = bitrate;
        config.allowHardware = s.allowHardware;
        encoder.reset();
        if (!hurry) hurry = std::make_unique<GpuHurry>(capture->device());
        try {
            encoder = VideoEncoder::create(capture->device(), config);
        } catch (const std::exception& e) {
            if (config.codec == Codec::H264) throw;
            FD_WARN("falling back to H.264: {}", e.what());
            config.codec = s.codec = Codec::H264;
            encoder = VideoEncoder::create(capture->device(), config);
        }
        if (fps > 60 && !encoder->hardware()) {
            fps = config.fps = 60;
            maxBitrate = budget(fps);
            rate_.setRange(kMinBitrate, maxBitrate);
            config.bitrate = bitrate = rate_.bitrate();
            encoder.reset();
            encoder = VideoEncoder::create(capture->device(), config);
        }
        slowSeconds = 0;
        width = w;
        height = h;
        ring.clear();
        for (int i = 0; i < 6; ++i)
            ring.push_back(createTexture(capture->device().device.Get(), w, h, DXGI_FORMAT_NV12,
                                         D3D11_BIND_RENDER_TARGET));
        converter = std::make_unique<Converter>(capture->device());
        keySent = 0;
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
                if (next.quality != s.quality) {
                    autoHeight = 0;
                    rate_.forget();
                }
                if (next.fps != s.fps || next.quality != s.quality || monitorChanged) {
                    fpsLimit = 0;
                    shortOfBandwidth = false;
                }
                // The settings are sent again for many reasons: a new encoder, which starts with
                // another large key frame, only if something in them has changed.
                const bool different = monitorChanged || next.quality != asked.quality || next.maxHeight != asked.maxHeight ||
                                       next.fps != asked.fps || next.codec != asked.codec || next.allowHardware != asked.allowHardware;
                asked = next;
                if (different) {
                    s = next;
                    if (monitorChanged) capture.reset();
                    encoder.reset();
                }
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
            const uint64_t interval = 1000000 / fps;
            auto refill = [&](uint64_t at) {
                tokens = std::min(kMaxTokens, tokens + static_cast<double>(at - refilled) / interval);
                refilled = at;
            };
            if (pending) {
                // wait for the next slot, then take whatever is newest at that moment
                refill(steadyUs());
                if (tokens < kReadyTokens)
                    timer.sleepUs(std::min<uint64_t>(
                        static_cast<uint64_t>((kReadyTokens - tokens) * interval) + 50, 20000));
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
                imageUs = steadyUs();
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
            if (!encoder) {
                rebuildEncoder();
                continue;  // the frame interval may have changed
            }

            const uint64_t t = steadyUs();
            refill(t);
            // After motion stops, a few extra frames sharpen the picture; afterwards a
            // slow heartbeat lets the viewer detect losses. The extra frames wait until the
            // source has clearly paused, so they never take the slot of a new image.
            const bool idleRefresh = !pending && ((refine > 0 && t - imageUs > interval * 3 / 2 && t - lastEncode >= interval) ||
                                                  t - lastEncode > 1000000);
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
                    // The network cannot take it yet. A viewer that confirms will soon make room,
                    // and then the newest picture goes; with a silent one this slot is given up.
                    if (rate_.feedback())
                        timer.sleepUs(2000);
                    else
                        tokens = 0;
                } else {
                    if (!pending && refine > 0) --refine;
                    const uint64_t stamp = pending ? imageUs : t;
                    auto& target = ring[ringNext++ % ring.size()];
                    converter->toNv12(capture->texture(), target.Get(), capture->rotation());
                    std::vector<EncodedFrame> frames;
                    if (keyDue) keyRequested_ = false;
                    const bool ok = encoder->encode(target.Get(), stamp, keyDue, frames);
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
                        if (const uint32_t id = callbacks_.frame(f, width, height, s.codec, f.timestampUs)) {
                            rate_.sent(id, f.data.size(), steadyUs());
                            if (f.keyFrame) {
                                keySent = id;
                                keySentAt = t;
                                FD_INFO("key frame of {} KB sent, target {} kbit/s", f.data.size() / 1024, bitrate / 1000);
                            }
                        }
                        ++statFrames;
                        failures = 0;
                    }
                    lastEncode = t;
                    // The extra frames take no slot: they have their own spacing, and what the person
                    // does next must not wait behind one of them.
                    if (pending || keyDue) tokens -= 1;
                    pending = false;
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
                    // When bandwidth runs short, extra frames per second go first, then pixels.
                    const bool fast = fps > 60;
                    lowSince = bpp < (fast ? 0.035 : 0.022) ? (lowSince ? lowSince : ms) : 0;
                    highSince = (autoHeight || shortOfBandwidth) && bpp > 0.07 ? (highSince ? highSince : ms) : 0;
                    if (lowSince && ms - lowSince > 4000 && (fast || height > 720)) {
                        if (fast) {
                            fpsLimit = 60;
                            shortOfBandwidth = true;
                        } else {
                            autoHeight = height > 1440 ? 1440 : height > 1080 ? 1080 : 720;
                        }
                        lowSince = 0;
                        encoder.reset();
                    } else if (highSince && ms - highSince > 15000) {
                        if (autoHeight) {
                            autoHeight = autoHeight >= 1440 ? 0 : autoHeight >= 1080 ? 1440 : 1080;
                        } else {
                            fpsLimit = 0;
                            shortOfBandwidth = false;
                        }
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
                slowSeconds = fps > 60 && encodeMs > 850.0 / fps ? slowSeconds + 1 : 0;
                if (slowSeconds >= 3) {
                    FD_WARN("encoding takes {:.1f} ms: limiting the stream to 60 frames per second", encodeMs);
                    fpsLimit = 60;
                    encoder.reset();
                }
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
