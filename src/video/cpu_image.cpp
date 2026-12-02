#include "video/cpu_image.h"

#include <algorithm>

namespace fd::video {
namespace {
inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

// BT.709, limited range, with 16 fractional bits. Y = 16 + 219 * Y', Cb/Cr = 128 + 224 * (B-Y', R-Y') / (2 (1-K)).
constexpr double kKr = 0.2126, kKb = 0.0722, kKg = 1.0 - kKr - kKb;
constexpr int fx(double v) { return static_cast<int>(v * 65536.0 + (v < 0 ? -0.5 : 0.5)); }
constexpr double kYScale = 219.0 / 255.0, kCScale = 224.0 / 255.0;
constexpr int kYr = fx(kYScale * kKr), kYg = fx(kYScale * kKg), kYb = fx(kYScale * kKb);
constexpr double kCbK = kCScale / (2.0 * (1.0 - kKb)), kCrK = kCScale / (2.0 * (1.0 - kKr));
constexpr int kCbr = fx(-kCbK * kKr), kCbg = fx(-kCbK * kKg), kCbb = fx(kCbK * (1.0 - kKb));
constexpr int kCrr = fx(kCrK * (1.0 - kKr)), kCrg = fx(-kCrK * kKg), kCrb = fx(-kCrK * kKb);
// the other way: R = 1.164 (Y-16) + 1.793 (Cr-128) ... in 16 fractional bits
constexpr double kYInv = 255.0 / 219.0, kCInv = 255.0 / 224.0;
constexpr int kInvY = fx(kYInv), kInvRv = fx(kCInv * 2.0 * (1.0 - kKr)), kInvBu = fx(kCInv * 2.0 * (1.0 - kKb));
constexpr int kInvGu = fx(kCInv * 2.0 * (1.0 - kKb) * kKb / kKg), kInvGv = fx(kCInv * 2.0 * (1.0 - kKr) * kKr / kKg);
}  // namespace

Image makeBgra(int width, int height) {
    Image img;
    img.width = width;
    img.height = height;
    img.stride[0] = width * 4;
    img.plane[0].assign(static_cast<size_t>(img.stride[0]) * height, 0);
    return img;
}

Image makeI420(int width, int height) {
    width &= ~1;
    height &= ~1;
    Image img;
    img.width = width;
    img.height = height;
    img.stride[0] = width;
    img.stride[1] = img.stride[2] = width / 2;
    img.plane[0].assign(static_cast<size_t>(width) * height, 0);
    img.plane[1].assign(static_cast<size_t>(width / 2) * (height / 2), 0);
    img.plane[2].assign(static_cast<size_t>(width / 2) * (height / 2), 0);
    return img;
}

void bgraToI420(const uint8_t* bgra, int stride, int width, int height, Image& out) {
    width &= ~1;
    height &= ~1;
    if (out.width != width || out.height != height || out.plane[0].empty()) out = makeI420(width, height);
    for (int row = 0; row < height; row += 2) {
        const uint8_t* p0 = bgra + static_cast<size_t>(row) * stride;
        const uint8_t* p1 = p0 + stride;
        uint8_t* y0 = out.plane[0].data() + static_cast<size_t>(row) * out.stride[0];
        uint8_t* y1 = y0 + out.stride[0];
        uint8_t* cb = out.plane[1].data() + static_cast<size_t>(row / 2) * out.stride[1];
        uint8_t* cr = out.plane[2].data() + static_cast<size_t>(row / 2) * out.stride[2];
        for (int x = 0; x < width; x += 2) {
            int sumR = 0, sumG = 0, sumB = 0;
            for (int k = 0; k < 2; ++k) {
                const uint8_t* a = p0 + (x + k) * 4;
                const uint8_t* b = p1 + (x + k) * 4;
                const int rA = a[2], gA = a[1], bA = a[0], rB = b[2], gB = b[1], bB = b[0];
                y0[x + k] = clamp8(16 + ((kYr * rA + kYg * gA + kYb * bA + 32768) >> 16));
                y1[x + k] = clamp8(16 + ((kYr * rB + kYg * gB + kYb * bB + 32768) >> 16));
                sumR += rA + rB;
                sumG += gA + gB;
                sumB += bA + bB;
            }
            const int r = (sumR + 2) >> 2, g = (sumG + 2) >> 2, b = (sumB + 2) >> 2;
            cb[x / 2] = clamp8(128 + ((kCbr * r + kCbg * g + kCbb * b + 32768) >> 16));
            cr[x / 2] = clamp8(128 + ((kCrr * r + kCrg * g + kCrb * b + 32768) >> 16));
        }
    }
}

void i420ToBgra(const uint8_t* y, int yStride, const uint8_t* u, const uint8_t* v, int uvStride, int width,
                int height, uint8_t* bgra, int rowStride) {
    for (int row = 0; row < height; ++row) {
        const uint8_t* yr = y + static_cast<size_t>(row) * yStride;
        const uint8_t* ur = u + static_cast<size_t>(row / 2) * uvStride;
        const uint8_t* vr = v + static_cast<size_t>(row / 2) * uvStride;
        uint8_t* out = bgra + static_cast<size_t>(row) * rowStride;
        for (int x = 0; x < width; ++x) {
            const int c = (yr[x] - 16) * kInvY + 32768;
            const int d = ur[x / 2] - 128, e = vr[x / 2] - 128;
            out[x * 4 + 0] = clamp8((c + kInvBu * d) >> 16);                 // B
            out[x * 4 + 1] = clamp8((c - kInvGu * d - kInvGv * e) >> 16);    // G
            out[x * 4 + 2] = clamp8((c + kInvRv * e) >> 16);                 // R
            out[x * 4 + 3] = 255;
        }
    }
}

void scaleBgra(const Image& src, int dstW, int dstH, Image& out) {
    if (out.width != dstW || out.height != dstH || out.plane[0].empty()) out = makeBgra(dstW, dstH);
    if (src.empty() || dstW <= 0 || dstH <= 0) return;
    if (src.width == dstW && src.height == dstH) {
        out.plane[0] = src.plane[0];
        return;
    }
    // horizontal pass into a picture as wide as the result and as tall as the source
    std::vector<uint8_t> mid(static_cast<size_t>(dstW) * src.height * 4);
    for (int x = 0; x < dstW; ++x) {
        const int x0 = static_cast<int>(static_cast<int64_t>(x) * src.width / dstW);
        int x1 = static_cast<int>(static_cast<int64_t>(x + 1) * src.width / dstW);
        if (x1 <= x0) x1 = x0 + 1;
        const int n = x1 - x0;
        for (int y = 0; y < src.height; ++y) {
            const uint8_t* p = src.plane[0].data() + static_cast<size_t>(y) * src.stride[0] + x0 * 4;
            int s0 = 0, s1 = 0, s2 = 0, s3 = 0;
            for (int k = 0; k < n; ++k, p += 4) {
                s0 += p[0];
                s1 += p[1];
                s2 += p[2];
                s3 += p[3];
            }
            uint8_t* d = &mid[(static_cast<size_t>(y) * dstW + x) * 4];
            d[0] = static_cast<uint8_t>((s0 + n / 2) / n);
            d[1] = static_cast<uint8_t>((s1 + n / 2) / n);
            d[2] = static_cast<uint8_t>((s2 + n / 2) / n);
            d[3] = static_cast<uint8_t>((s3 + n / 2) / n);
        }
    }
    // vertical pass
    for (int y = 0; y < dstH; ++y) {
        const int y0 = static_cast<int>(static_cast<int64_t>(y) * src.height / dstH);
        int y1 = static_cast<int>(static_cast<int64_t>(y + 1) * src.height / dstH);
        if (y1 <= y0) y1 = y0 + 1;
        const int n = y1 - y0;
        uint8_t* d = out.plane[0].data() + static_cast<size_t>(y) * out.stride[0];
        for (int x = 0; x < dstW * 4; ++x) {
            int sum = 0;
            for (int k = 0; k < n; ++k) sum += mid[(static_cast<size_t>(y0 + k) * dstW) * 4 + x];
            d[x] = static_cast<uint8_t>((sum + n / 2) / n);
        }
    }
}

}  // namespace fd::video
