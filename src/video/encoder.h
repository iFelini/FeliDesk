// Low latency H.264 / HEVC encoding through Media Foundation. Hardware transforms
// (NVENC, AMD AMF, Intel Quick Sync, exposed by the GPU drivers) are preferred; the
// Microsoft software H.264 encoder is the fallback.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "session/protocol.h"
#include "video/d3d.h"

namespace fd::video {

struct EncoderConfig {
    Codec codec = Codec::H264;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrate = 8'000'000;
    bool allowHardware = true;
};

struct EncodedFrame {
    Bytes data;  // Annex B
    bool keyFrame = false;
    uint64_t timestampUs = 0;
};

class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;
    // Encodes one NV12 texture. Output may contain zero or more frames.
    // Returns false when the encoder has failed and must be recreated.
    virtual bool encode(ID3D11Texture2D* nv12, uint64_t timestampUs, bool forceKeyFrame,
                        std::vector<EncodedFrame>& out) = 0;
    virtual void setBitrate(int bitsPerSecond) = 0;
    virtual const std::string& name() const = 0;
    virtual bool hardware() const = 0;

    static std::unique_ptr<VideoEncoder> create(const Device& device, const EncoderConfig& config);
};

// Names of the hardware encoders present for a codec on the given adapter.
std::vector<std::string> listHardwareEncoders(const Device& device, Codec codec);

}  // namespace fd::video
