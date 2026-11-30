#include "video/receiver.h"

#include <objbase.h>

#include <algorithm>
#include <chrono>

#include "core/log.h"

namespace fd::video {
namespace {
constexpr uint64_t kGapTimeoutMs = 250;
constexpr uint64_t kKeyRequestIntervalMs = 500;
constexpr size_t kMaxPendingFrames = 240;
// Far more than a line can have on its way, far less than 240 frames of the largest size.
constexpr size_t kMaxPendingBytes = 64 * 1024 * 1024;
}  // namespace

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

void VideoReceiver::setOutput(const Device& device, std::function<void()> frameReady) {
    {
        std::lock_guard lock(outputMutex_);
        device_ = device;
        frameReady_ = std::move(frameReady);
        ++outputGeneration_;
    }
    reset();
}

void VideoReceiver::clearOutput() {
    std::lock_guard present(presentMutex_);  // waits for a picture being copied
    std::lock_guard lock(outputMutex_);
    frameReady_ = nullptr;
    device_ = {};
    ++outputGeneration_;
    std::lock_guard front(frontMutex_);
    textures_[0].Reset();
    textures_[1].Reset();
    front_ = -1;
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

void VideoReceiver::present(const DecodedImage& image) {
    std::lock_guard presenting(presentMutex_);
    Device device;
    {
        std::lock_guard lock(outputMutex_);
        if (!frameReady_) return;
        device = device_;
    }
    const UINT w = static_cast<UINT>(image.visible.right - image.visible.left) & ~1u;
    const UINT h = static_cast<UINT>(image.visible.bottom - image.visible.top) & ~1u;
    if (!w || !h) return;
    const int back = front_ == 0 ? 1 : 0;
    D3D11_TEXTURE2D_DESC desc{};
    if (textures_[back]) textures_[back]->GetDesc(&desc);
    ComPtr<ID3D11Device> owner;
    if (textures_[back]) textures_[back]->GetDevice(&owner);
    // the video processor only accepts input textures that carry the render target flag
    if (!textures_[back] || desc.Width != w || desc.Height != h || owner.Get() != device.device.Get())
        textures_[back] = createTexture(device.device.Get(), w, h, DXGI_FORMAT_NV12,
                                        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
    D3D11_BOX box{static_cast<UINT>(image.visible.left), static_cast<UINT>(image.visible.top), 0,
                  static_cast<UINT>(image.visible.left) + w, static_cast<UINT>(image.visible.top) + h, 1};
    device.context->CopySubresourceRegion(textures_[back].Get(), 0, 0, 0, 0, image.texture, image.subresource, &box);
    {
        std::lock_guard lock(frontMutex_);
        front_ = back;
        frontW_ = static_cast<int>(w);
        frontH_ = static_cast<int>(h);
    }
    std::function<void()> ready;
    {
        std::lock_guard lock(outputMutex_);
        ready = frameReady_;
    }
    if (ready) ready();
}

bool VideoReceiver::withFrame(const std::function<void(ID3D11Texture2D*, int, int)>& use) {
    std::lock_guard lock(frontMutex_);
    if (front_ < 0 || !textures_[front_]) return false;
    use(textures_[front_].Get(), frontW_, frontH_);
    return true;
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

void VideoReceiver::run() {
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::unique_ptr<VideoDecoder> decoder;
    uint64_t generation = 0;
    int width = 0, height = 0;
    Codec codec = Codec::H264;
    uint64_t statStart = steadyMs(), statBytes = 0, decoded = 0, total = 0;
    double decodeMs = 0, latency = -1;

    while (!stop_) {
        Frame frame;
        bool have = false, wantKey = false;
        {
            std::unique_lock lock(mutex_);
            // Sleep only if there is nothing to do: a frame completed while the previous one
            // was being decoded has already signalled, and must not wait for the timeout.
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
        // process every frame that is ready before sleeping again
        while (have && !stop_) {
            try {
                Device device;
                bool active;
                {
                    std::lock_guard lock(outputMutex_);
                    device = device_;
                    active = frameReady_ != nullptr;
                    if (generation != outputGeneration_) {
                        generation = outputGeneration_;
                        decoder.reset();
                    }
                }
                if (active) {
                    const auto& h = frame.header;
                    if (!decoder || h.width != width || h.height != height || static_cast<Codec>(h.codec) != codec) {
                        if (!(h.flags & kVideoKeyFrame)) {
                            std::lock_guard lock(mutex_);
                            needKey_ = true;
                            break;
                        }
                        width = h.width;
                        height = h.height;
                        codec = static_cast<Codec>(h.codec);
                        decoder.reset();
                        decoder = VideoDecoder::create(device, codec, width, height);
                    }
                    const uint64_t start = steadyUs();
                    const bool ok = decoder->decode(frame.data.data(), frame.data.size(), h.captureUs,
                                                    [&](const DecodedImage& image) {
                                                        present(image);
                                                        ++decoded;
                                                        ++total;
                                                        if (haveOffset_) {
                                                            const double l = (static_cast<int64_t>(steadyUs()) +
                                                                              clockOffset_ -
                                                                              static_cast<int64_t>(image.timestampUs)) /
                                                                             1000.0;
                                                            if (l >= 0 && l < 60000)
                                                                latency = latency < 0 ? l : latency * 0.9 + l * 0.1;
                                                        }
                                                    });
                    const double ms = (steadyUs() - start) / 1000.0;
                    decodeMs = decodeMs == 0 ? ms : decodeMs * 0.9 + ms * 0.1;
                    if (!ok) {
                        decoder.reset();
                        std::lock_guard lock(mutex_);
                        needKey_ = true;
                        break;
                    }
                }
            } catch (const std::exception& e) {
                FD_ERROR("video decoding: {}", e.what());
                decoder.reset();
                std::lock_guard lock(mutex_);
                needKey_ = true;
                break;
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
            stats_.fps = decoded / seconds;
            stats_.kbps = (bytes_ - statBytes) * 8.0 / 1000.0 / seconds;
            stats_.decodeMs = decodeMs;
            stats_.latencyMs = latency;
            stats_.framesDecoded = total;
            stats_.hardwareDecoder = decoder && decoder->hardware();
            statBytes = bytes_;
            statStart = now;
            decoded = 0;
        }
    }
    decoder.reset();
    CoUninitialize();
}

}  // namespace fd::video
