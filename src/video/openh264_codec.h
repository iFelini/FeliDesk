// H.264 encoding and decoding in software with OpenH264 (https://www.openh264.org), for Linux. The
// streams are Annex B, as those of the Media Foundation codecs on Windows, so the two systems
// understand each other.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "core/util.h"
#include "video/cpu_image.h"

namespace fd::video {

struct CpuEncoderConfig {
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrate = 8'000'000;  // bits per second
};

struct CpuEncodedFrame {
    Bytes data;  // Annex B
    bool keyFrame = false;
    uint64_t timestampUs = 0;
};

// What a host encodes with: the processor (below) or a graphics card (nvenc_codec.h).
class H264Encoder {
public:
    virtual ~H264Encoder() = default;
    // Encodes one picture (even sizes). False when the encoder failed and must be recreated.
    // Nothing is added to `out` for a frame the rate control skipped.
    virtual bool encode(const Image& i420, uint64_t timestampUs, bool forceKeyFrame, std::vector<CpuEncodedFrame>& out) = 0;
    virtual void setBitrate(int bitsPerSecond) = 0;
    virtual const std::string& name() const = 0;
    virtual bool hardware() const { return false; }
};

class CpuH264Encoder : public H264Encoder {
public:
    // Null if OpenH264 cannot be started.
    static std::unique_ptr<CpuH264Encoder> create(const CpuEncoderConfig& config);
    ~CpuH264Encoder() override;
    bool encode(const Image& i420, uint64_t timestampUs, bool forceKeyFrame, std::vector<CpuEncodedFrame>& out) override;
    void setBitrate(int bitsPerSecond) override;
    const std::string& name() const override { return name_; }

private:
    CpuH264Encoder() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string name_ = "OpenH264";
};

class CpuH264Decoder {
public:
    static std::unique_ptr<CpuH264Decoder> create();
    ~CpuH264Decoder();
    // Decodes a frame. Returns true when a picture came out, with `out` filled (BGRA) unless `picture`
    // is false: a frame that is only needed for those after it is not turned into colours.
    // `failed` is set when the stream is damaged and a key frame is needed. `colourMs`, if given,
    // receives the time spent on the colours.
    bool decode(const uint8_t* data, size_t size, Image& out, bool& failed, bool picture = true, double* colourMs = nullptr);

private:
    CpuH264Decoder() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fd::video
