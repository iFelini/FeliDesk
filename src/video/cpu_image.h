// Pictures in ordinary memory, and the colour conversions the video code on Linux needs.
// (On Windows the GPU does this work: see video/convert.h.)
#pragma once
#include <cstdint>
#include <vector>

namespace fd::video {

// A picture of 8-bit planes: BGRA (one plane) or I420 (three planes, chroma at half size).
struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> plane[3];
    int stride[3] = {0, 0, 0};
    bool empty() const { return width == 0 || height == 0; }
};

// `width` and `height` are made even: I420 has one chroma sample for every 2x2 pixels.
Image makeBgra(int width, int height);
Image makeI420(int width, int height);

// Desktop image (BGRA, full range) -> I420 (BT.709, limited range), as the video processor of
// Windows does. `bgra` has `stride` bytes per row.
void bgraToI420(const uint8_t* bgra, int stride, int width, int height, Image& out);
// The other way round, to show a decoded picture. `rowStride` is of the destination.
void i420ToBgra(const uint8_t* y, int yStride, const uint8_t* u, const uint8_t* v, int uvStride, int width,
                int height, uint8_t* bgra, int rowStride);

// Scales a BGRA picture to another size by averaging the pixels each new one covers, which keeps
// text readable when the picture is made smaller.
void scaleBgra(const Image& source, int width, int height, Image& out);

}  // namespace fd::video
