// H.264 / HEVC decoding through Media Foundation, using DXVA hardware acceleration
// when the GPU supports it and falling back to system memory decoding otherwise.
#pragma once
#include <functional>
#include <memory>

#include "session/protocol.h"
#include "video/d3d.h"

namespace fd::video {

struct DecodedImage {
    ID3D11Texture2D* texture;  // NV12
    UINT subresource;
    RECT visible;  // picture area inside the texture
    uint64_t timestampUs;
};

class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;
    // Calls `output` (synchronously) for every picture that becomes available.
    virtual bool decode(const uint8_t* data, size_t size, uint64_t timestampUs,
                        const std::function<void(const DecodedImage&)>& output) = 0;
    virtual bool hardware() const = 0;

    static std::unique_ptr<VideoDecoder> create(const Device& device, Codec codec, int width, int height);
    static bool supports(Codec codec);
};

}  // namespace fd::video
