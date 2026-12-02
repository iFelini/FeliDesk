// Viewer side video thread: reassembles frames from the network, decodes them in order,
// recovers from losses with key frame requests and keeps the newest picture for display.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

#include "core/util.h"
#include "session/protocol.h"
#ifdef _WIN32
#include "video/decoder.h"
#else
#include "video/cpu_image.h"
#endif

namespace fd::video {

inline constexpr uint64_t kGapTimeoutMs = 250;
inline constexpr uint64_t kKeyRequestIntervalMs = 500;
inline constexpr size_t kMaxPendingFrames = 240;
// Far more than a line can have on its way, far less than 240 frames of the largest size.
inline constexpr size_t kMaxPendingBytes = 64 * 1024 * 1024;

struct ReceiverStats {
    int width = 0, height = 0;
    double fps = 0;
    double kbps = 0;
    double decodeMs = 0;
    double latencyMs = -1;  // capture on the host to decoded here
    uint64_t framesDecoded = 0;
    uint64_t framesLost = 0;
    bool hardwareDecoder = false;
    Codec codec = Codec::H264;
};

class VideoReceiver {
public:
    // rrived is told, on the network thread, of every frame that is here as a whole.
    VideoReceiver(std::function<void()> requestKeyFrame, std::function<void()> reportLoss,
                  std::function<void(uint32_t frame, uint64_t captureUs)> arrived = {});
    ~VideoReceiver();

#ifdef _WIN32
    // Device used for decoding; the renderer must use the same one.
    void setOutput(const Device& device, std::function<void()> frameReady);
#else
    // Pictures are decoded in software; `frameReady` is told, on the decoding thread, of every new one.
    void setOutput(std::function<void()> frameReady);
#endif
    void clearOutput();
    void push(const uint8_t* data, size_t size);  // network thread
    void reset();                                 // after a reconnection
    // Host clock minus local clock, in microseconds (from ping measurements).
    void setClockOffset(int64_t offsetUs);
#ifdef _WIN32
    // Locks the newest picture while `use` runs. Returns false if there is none yet.
    bool withFrame(const std::function<void(ID3D11Texture2D*, int width, int height)>& use);
#else
    // Locks the newest picture (BGRA) while `use` runs. Returns false if there is none yet.
    bool withFrame(const std::function<void(const Image& picture)>& use);
#endif
    ReceiverStats stats();
    size_t waitingBytes();  // held for frames not shown yet

private:
    struct Frame {
        VideoChunkHeader header{};
        Bytes data;
        std::vector<bool> have;
        uint16_t received = 0;
        uint64_t completedMs = 0;
        bool complete() const { return received == have.size(); }
    };
    void run();
    bool takeNext(Frame& out);
#ifdef _WIN32
    void present(const DecodedImage& image);
#endif

    std::function<void()> requestKey_, reportLoss_;
    const std::function<void(uint32_t, uint64_t)> arrived_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::map<uint32_t, Frame> frames_;
    uint32_t expected_ = 0;
    uint32_t lastDelivered_ = 0;
    bool delivered_ = false;
    bool needKey_ = true;
    bool restart_ = false;
    uint64_t lastKeyRequest_ = 0;
    uint64_t bytes_ = 0, lost_ = 0;

    std::mutex outputMutex_;
    std::function<void()> frameReady_;
    std::atomic<uint64_t> outputGeneration_{0};
    std::mutex frontMutex_;
#ifdef _WIN32
    std::mutex presentMutex_;  // guards the textures against clearOutput()
    Device device_;
    ComPtr<ID3D11Texture2D> textures_[2];
    int front_ = -1;
    int frontW_ = 0, frontH_ = 0;
#else
    Image front_;  // the newest picture, BGRA
    bool haveFront_ = false;
#endif

    ReceiverStats stats_;
    std::atomic<int64_t> clockOffset_{0};
    std::atomic<bool> haveOffset_{false};
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace fd::video
