// Host side video thread: capture -> GPU scale/convert -> encode, with frame pacing and
// congestion-driven bitrate adaptation.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

#include "core/config.h"
#include "video/capture.h"
#include "video/convert.h"
#include "video/encoder.h"

namespace fd::video {

struct StreamSettings {
    int monitor = 0;
    Quality quality = Quality::Auto;
    int maxHeight = 0;  // 0 = native
    int fps = 60;
    Codec codec = Codec::H264;
    bool allowHardware = true;
    bool forceGdi = false;
};

struct PipelineStats {
    std::string encoder;
    std::string capture;
    bool hardware = false;
    int width = 0, height = 0, fps = 0;
    int targetKbps = 0;
    double encodeMs = 0;
    double sentFps = 0;
};

class HostPipeline {
public:
    struct Callbacks {  // invoked on the video thread
        std::function<void(const EncodedFrame&, int width, int height, Codec codec, uint64_t captureUs)> frame;
        std::function<void(const CursorState&, bool shapeChanged)> cursor;
        std::function<size_t()> backlog;  // bytes queued for the network
        std::function<void(const std::vector<MonitorInfo>&, int current)> monitors;
        std::function<void(const std::string&)> error;
    };
    HostPipeline(StreamSettings settings, Callbacks callbacks);
    ~HostPipeline();

    void update(const StreamSettings& settings);
    void requestKeyFrame() { keyRequested_ = true; }
    void reportLoss() { lossReported_ = true; }
    PipelineStats stats() const;

private:
    void run();

    Callbacks callbacks_;
    mutable std::mutex mutex_;
    StreamSettings settings_;
    PipelineStats stats_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> changed_{true};
    std::atomic<bool> keyRequested_{false};
    std::atomic<bool> lossReported_{false};
    std::thread thread_;
};

}  // namespace fd::video
