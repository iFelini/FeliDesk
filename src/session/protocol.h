// Binary layouts used inside the encrypted data channels. Control traffic is JSON
// ({"t": "..."}); media and input use compact fixed headers (little endian).
#pragma once
#include <cstdint>

namespace fd {

enum class Codec : uint8_t { H264 = 0, Hevc = 1 };

#pragma pack(push, 1)
struct VideoChunkHeader {
    uint8_t magic;  // 'V'
    uint8_t flags;  // kVideoKeyFrame
    uint8_t codec;
    uint8_t reserved;
    uint32_t frameId;
    uint16_t chunk;
    uint16_t chunks;
    uint32_t frameBytes;
    uint64_t captureUs;  // sender's monotonic clock
    uint16_t width;
    uint16_t height;
};

struct AudioPacketHeader {
    uint8_t magic;  // 'A'
    uint8_t reserved;
    uint16_t samples;
    uint32_t sequence;
};

enum class InputType : uint8_t { MouseMove = 1, MouseButton = 2, Wheel = 3, Key = 4, ReleaseAll = 5 };

struct InputEvent {
    uint8_t type;   // InputType
    uint8_t flags;  // kInput*
    int16_t data;   // wheel delta or mouse button (0 left, 1 right, 2 middle, 3 X1, 4 X2)
    uint16_t x;     // 0..65535 across the captured monitor
    uint16_t y;
    uint16_t scan;  // keyboard scan code
    uint16_t vk;    // virtual key (used when there is no scan code)
};
#pragma pack(pop)

inline constexpr uint8_t kVideoKeyFrame = 1;
inline constexpr uint8_t kInputDown = 1;
inline constexpr uint8_t kInputExtended = 2;
inline constexpr uint8_t kInputHorizontal = 4;
inline constexpr uint8_t kInputHasPosition = 8;

inline constexpr size_t kVideoChunkPayload = 60 * 1024;
inline constexpr size_t kMaxFrameBytes = 16 * 1024 * 1024;

}  // namespace fd
