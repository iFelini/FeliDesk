// H.264 encoding on an NVIDIA card (NVENC), for a host on Linux. The libraries of the driver are
// loaded while running: without them, or without such a card, the software encoder is used.
#pragma once
#include <memory>

#include "video/openh264_codec.h"

namespace fd::video {

// Null where there is no card that can do it (or FELIDESK_SOFTWARE_ENCODER is set); the reason is
// written in the log.
std::unique_ptr<H264Encoder> createNvencEncoder(const CpuEncoderConfig& config);

}  // namespace fd::video
