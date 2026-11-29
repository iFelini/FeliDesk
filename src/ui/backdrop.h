// The warm-to-night background of the windows, computed pixel by pixel. Direct2D gradients
// show visible bands on dark colours, because neighbouring 8-bit values are far apart for
// the eye; here the colour is computed exactly and dithered with a noise of one level, and
// every transition is smooth, so no step or edge can be seen.
#pragma once
#include <cstdint>
#include <vector>

namespace fd::ui {

// BGRA pixels, opaque, `width` * 4 bytes per row.
std::vector<uint8_t> paintBackdrop(int width, int height);

}  // namespace fd::ui
