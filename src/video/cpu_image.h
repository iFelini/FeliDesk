// Pictures in ordinary memory, and the colour conversions the video code on Linux needs.
// (On Windows the GPU does this work: see video/convert.h.)
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace fd::video {

// Where a received picture has been and when, for measuring the delay (microseconds; 0 if unknown).
struct PictureTimes {
    uint32_t frame = 0;
    uint64_t captureUs = 0;  // taken on the other computer, on its clock
    uint64_t arrivedUs = 0;  // whole here
    uint64_t decodedUs = 0;  // ready to be drawn
};

// A picture of 8-bit planes: BGRA (one plane) or I420 (three planes, chroma at half size).
struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> plane[3];
    int stride[3] = {0, 0, 0};
    PictureTimes times;
    bool empty() const { return width == 0 || height == 0; }
};

// Runs `work(first, last)` over bands of the rows 0..rows (each band a multiple of `step` rows, but
// for the last) on the threads this computer can spare, and returns when all are done.
void parallelRows(int rows, int step, const std::function<void(int first, int last)>& work);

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

// A screen that is turned or mirrored is taken as its panel is mounted. `transform` is the one of Wayland:
// 0..3 so many quarter turns, 4..7 the same after mirroring. Sets (px, py) to the place, in the picture of a
// panel of `width` x `height`, of the pixel that the person at the screen sees at (x, y).
void panelPlace(int transform, int width, int height, int x, int y, int& px, int& py);
// The picture of such a panel as the person sees it: with a quarter turn width and height change places.
void uprightBgra(const Image& panel, int transform, Image& out);

// Half the size in both directions (each new pixel the average of four): the first step of a large
// reduction, so that a quick two by two filter is enough for the rest.
void halveBgra(const uint8_t* bgra, int stride, int width, int height, Image& out);

}  // namespace fd::video
