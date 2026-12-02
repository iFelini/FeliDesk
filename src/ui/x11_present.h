// The one thing the Linux canvas asks of the windows: to show a finished picture.
#pragma once
#include <cstdint>

#include "ui/uicompat.h"

namespace fd::ui {

// Copies a BGRA picture (opaque) of `width` x `height` pixels to the X11 window `window`.
bool presentSurface(HWND window, const uint8_t* bgra, int width, int height, int stride);

}  // namespace fd::ui
