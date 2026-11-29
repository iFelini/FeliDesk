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

// Text carries one UTF-16 unit in `data`, to be typed as a character whatever the layout
// (see input/keyboard.h). A host that supports it reports its layout: "layout" messages.
enum class InputType : uint8_t { MouseMove = 1, MouseButton = 2, Wheel = 3, Key = 4, ReleaseAll = 5, Text = 6 };

// Pointer movements with no button held may travel on the separate "motion" channel,
// unordered and never retransmitted, so that a lost packet cannot delay the input that
// follows it. `data` then carries a sequence number and late arrivals are discarded. A host
// announces that it listens on that channel with "motion": true in its "accepted" message.
//
// Audio mixer (control channel), offered by a host with "mixer": true in "accepted":
//   viewer: {"t":"mixer","watch":bool}  asks to be told which applications play sound
//   viewer: {"t":"mix","apps":[{"id":"x.exe","volume":0..1,"muted":bool}]}  the whole choice
//   host:   {"t":"apps","list":[{"id":"x.exe","name":"X","active":bool}]}
// It only changes what is sent to the viewer.
//
// Video pacing (control channel), with a host announcing "vack": true in "accepted":
//   viewer: {"t":"vack","f":id}  frame "f" has arrived whole
// The host then keeps only a little video on its way (see video/rate_control.h).
//
// The owner's mouse (control channel, host to a viewer allowed to control):
//   {"t":"owner","active":bool,"x":int,"y":int}  where the owner left the pointer, in pixels
//   of the monitor being shown; "active" while the owner is using it, when the viewer's
//   mouse is ignored.
struct InputEvent {
    uint8_t type;   // InputType
    uint8_t flags;  // kInput*
    int16_t data;   // wheel delta, mouse button (0 left, 1 right, 2 middle, 3 X1, 4 X2) or sequence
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

// The frame rates a stream can use. Anything above 60 also depends on the host's monitor,
// encoder and bandwidth (see HostPipeline).
inline constexpr int normalizedFps(int fps) { return fps <= 30 ? 30 : fps <= 60 ? 60 : fps <= 120 ? 120 : 144; }

inline constexpr size_t kVideoChunkPayload = 60 * 1024;
inline constexpr size_t kMaxFrameBytes = 16 * 1024 * 1024;

}  // namespace fd
