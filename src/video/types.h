// What the video code of both systems hands over: monitors, the pointer's picture and encoded
// frames. (Direct3D and Media Foundation on Windows, X11 and OpenH264 on Linux sit behind them.)
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/util.h"

namespace fd::video {

struct MonitorInfo {
    int index = 0;
    std::string name;       // friendly name
    std::wstring device;    // "\.\DISPLAY1" on Windows, the output name on Linux
    RECT rect{};            // desktop coordinates, physical pixels
    bool primary = false;
    int rotation = 0;       // 0, 90, 180, 270
    int width() const { return static_cast<int>(rect.right - rect.left); }
    int height() const { return static_cast<int>(rect.bottom - rect.top); }
};

struct CursorState {
    bool visible = false;
    int x = 0, y = 0;  // hotspot position relative to the monitor
    uint64_t shapeSerial = 0;
    int width = 0, height = 0, hotX = 0, hotY = 0;
    Bytes pixels;  // BGRA, straight alpha
};

struct EncodedFrame {
    Bytes data;  // Annex B
    bool keyFrame = false;
    uint64_t timestampUs = 0;
};

}  // namespace fd::video
