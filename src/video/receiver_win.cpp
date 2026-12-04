// The Windows side of the video receiver: pictures are decoded by Media Foundation into textures of
// the same Direct3D device the renderer draws with.
#include <objbase.h>

#include <algorithm>
#include <chrono>

#include "core/log.h"
#include "video/receiver.h"

namespace fd::video {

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

void VideoReceiver::run() {
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::unique_ptr<VideoDecoder> decoder;
    uint64_t generation = 0;
    int width = 0, height = 0;
    Codec codec = Codec::H264;
    uint64_t statStart = steadyMs(), statBytes = 0, decoded = 0, total = 0;
    double decodeMs = 0, latency = -1;
    uint64_t startedMs = steadyMs();  // how long a connection takes to show its first picture
    int keysAsked = 0;
    bool firstShown = false;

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
                                                        if (!firstShown) {
                                                            firstShown = true;
                                                            FD_INFO("video: first picture {} ms after the session started ({}x{}, {} key frames asked for)",
                                                                    steadyMs() - startedMs, width, height, keysAsked);
                                                        }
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
