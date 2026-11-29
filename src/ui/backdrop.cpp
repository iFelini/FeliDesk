#include "ui/backdrop.h"

#include <algorithm>
#include <cmath>
#include <thread>

#include "ui/gfx.h"

namespace fd::ui {
namespace {

constexpr float kMiddle = 0.45f;  // where the deep brown sits along the diagonal

// Cubic through the three colours with a continuous slope at the middle one: a straight
// blend would leave a visible crease there.
struct Ramp {
    float from, middle, to, slope;
    Ramp(float a, float b, float c) : from(a), middle(b), to(c) {
        const float first = (b - a) / kMiddle, second = (c - b) / (1 - kMiddle);
        slope = first * second > 0 ? 2 * first * second / (first + second) : 0.0f;
    }
    float at(float t) const {
        const bool upper = t < kMiddle;
        const float span = upper ? kMiddle : 1 - kMiddle;
        const float u = (upper ? t : t - kMiddle) / span;
        const float p0 = upper ? from : middle, p1 = upper ? middle : to;
        const float straight = (p1 - p0) / span;
        const float m0 = (upper ? straight : slope) * span, m1 = (upper ? slope : straight) * span;
        const float u2 = u * u, u3 = u2 * u;
        return p0 * (2 * u3 - 3 * u2 + 1) + m0 * (u3 - 2 * u2 + u) + p1 * (-2 * u3 + 3 * u2) + m1 * (u3 - u2);
    }
};

// A soft light: full at the centre, gone at the rim, flat at both so neither shows.
struct Glow {
    float x, y, rx, ry;
    Color color;
    float strength;
    void apply(float px, float py, float (&rgb)[3]) const {
        const float dx = (px - x) / rx, dy = (py - y) / ry;
        const float d2 = dx * dx + dy * dy;
        if (d2 >= 1) return;
        const float d = std::sqrt(d2);
        const float a = strength * (1 - d * d * (3 - 2 * d));
        const float target[3] = {color.r * 255, color.g * 255, color.b * 255};
        for (int i = 0; i < 3; ++i) rgb[i] += (target[i] - rgb[i]) * a;
    }
};

// Two uniform values per pixel; their difference is the usual triangular dither noise.
float noise(uint32_t x, uint32_t y) {
    uint32_t h = x * 0x9E3779B1u ^ (y * 0x85EBCA77u + 0x27D4EB2Fu);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return (static_cast<float>(h & 0xFFFF) - static_cast<float>(h >> 16)) / 65536.0f;
}

}  // namespace

std::vector<uint8_t> paintBackdrop(int width, int height) {
    if (width <= 0 || height <= 0) return {};
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const Color warm(theme::kWarm), deep(theme::kWarmDeep), night(theme::kNight);
    const Ramp red(warm.r * 255, deep.r * 255, night.r * 255);
    const Ramp green(warm.g * 255, deep.g * 255, night.g * 255);
    const Ramp blue(warm.b * 255, deep.b * 255, night.b * 255);
    const Glow glows[] = {{w * 0.08f, h * 0.02f, w * 0.55f, h * 0.55f, Color(0x7A4A3A), 0.28f},
                          {w * 0.95f, h * 1.02f, w * 0.60f, h * 0.65f, Color(0x1D3A78), 0.38f}};
    // the diagonal the colours follow
    const float ax = w * 0.25f, dx = w * 0.5f, dy = h, length = dx * dx + dy * dy;

    auto rows = [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const float py = y + 0.5f;
            uint8_t* out = pixels.data() + static_cast<size_t>(y) * width * 4;
            for (int x = 0; x < width; ++x, out += 4) {
                const float px = x + 0.5f;
                const float t = std::clamp(((px - ax) * dx + py * dy) / length, 0.0f, 1.0f);
                float rgb[3] = {red.at(t), green.at(t), blue.at(t)};
                for (const Glow& glow : glows) glow.apply(px, py, rgb);
                const float grain = noise(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) + 0.5f;
                for (int c = 0; c < 3; ++c)
                    out[2 - c] = static_cast<uint8_t>(std::clamp(rgb[c] + grain, 0.0f, 255.0f));
                out[3] = 255;
            }
        }
    };
    // large windows are shared between a few threads so that resizing stays fluid
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const int parts = width * height < 400'000 ? 1 : static_cast<int>(std::min(cores, 8u));
    std::vector<std::thread> workers;
    for (int i = 1; i < parts; ++i) workers.emplace_back(rows, height * i / parts, height * (i + 1) / parts);
    rows(0, height / parts);
    for (auto& worker : workers) worker.join();
    return pixels;
}

}  // namespace fd::ui
