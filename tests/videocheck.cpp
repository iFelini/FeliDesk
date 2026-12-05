// Checks of the H.264 codec used on Linux (OpenH264) and of the colour conversions, on pictures
// made up here: no screen and no network are needed.
//
//   felidesk_videocheck
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

#include "video/cpu_image.h"
#include "video/openh264_codec.h"
#ifdef FD_HAVE_NVENC
#include "video/nvenc_codec.h"
#endif

using namespace fd;
using namespace fd::video;

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("[FAIL] %s\n", what);
    }
}
#define CHECK(x) check((x), #x)

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A moving picture that looks a little like a desktop: a gradient, lines of "text", a window
// that travels across it and a coloured square that grows.
Image makeScene(int w, int h, int frame, bool textured = false) {
    Image img = makeBgra(w, h);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = img.plane[0].data() + static_cast<size_t>(y) * img.stride[0];
        for (int x = 0; x < w; ++x) {
            uint8_t* p = row + x * 4;
            p[0] = static_cast<uint8_t>(40 + 80 * x / w);
            p[1] = static_cast<uint8_t>(30 + 60 * y / h);
            p[2] = static_cast<uint8_t>(60 + 40 * (x + y) / (w + h));
            p[3] = 255;
        }
    }
    auto box = [&](int x0, int y0, int bw, int bh, uint8_t b, uint8_t g, uint8_t r) {
        for (int y = std::max(0, y0); y < std::min(h, y0 + bh); ++y)
            for (int x = std::max(0, x0); x < std::min(w, x0 + bw); ++x) {
                uint8_t* p = img.plane[0].data() + static_cast<size_t>(y) * img.stride[0] + x * 4;
                p[0] = b, p[1] = g, p[2] = r;
            }
    };
    box(20 + frame * 6 % (w - 400), 80 + frame * 2 % (h - 300), 360, 220, 235, 235, 235);  // a window
    for (int line = 0; line < 8; ++line) box(40 + frame * 6 % (w - 400), 100 + line * 24 + frame * 2 % (h - 300), 200 + line * 10, 8, 30, 30, 30);
    box(w - 140, h - 140, 60 + frame, 60 + frame, 40, 60, 230);
    if (textured) {
        // a photograph-like area that changes all the time: it cannot be sent for nothing
        std::mt19937 gen(static_cast<unsigned>(frame) * 7919u + 1u);
        for (int y = h / 2; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint8_t* p = img.plane[0].data() + static_cast<size_t>(y) * img.stride[0] + x * 4;
                const uint8_t n = static_cast<uint8_t>(gen());
                p[0] = p[1] = p[2] = n;
            }
    }
    return img;
}

double psnr(const Image& a, const Image& b) {
    if (a.width != b.width || a.height != b.height) return 0;
    double sum = 0;
    size_t count = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x)
            for (int c = 0; c < 3; ++c) {
                const double d = double(a.plane[0][static_cast<size_t>(y) * a.stride[0] + x * 4 + c]) -
                                 double(b.plane[0][static_cast<size_t>(y) * b.stride[0] + x * 4 + c]);
                sum += d * d;
                ++count;
            }
    const double mse = sum / double(count);
    return mse < 1e-9 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

bool hasNal(const Bytes& stream, int type) {
    for (size_t i = 0; i + 4 < stream.size(); ++i)
        if (stream[i] == 0 && stream[i + 1] == 0 && stream[i + 2] == 1 && (stream[i + 3] & 0x1F) == type) return true;
    return false;
}

void testColour() {
    // a flat colour keeps its meaning
    for (const auto& c : {std::array<uint8_t, 3>{0, 0, 255}, {0, 255, 0}, {255, 0, 0}, {255, 255, 255}, {0, 0, 0}, {128, 128, 128}}) {
        Image src = makeBgra(64, 64);
        for (size_t i = 0; i < src.plane[0].size(); i += 4) {
            src.plane[0][i] = c[0], src.plane[0][i + 1] = c[1], src.plane[0][i + 2] = c[2], src.plane[0][i + 3] = 255;
        }
        Image yuv;
        bgraToI420(src.plane[0].data(), src.stride[0], 64, 64, yuv);
        Image back = makeBgra(64, 64);
        i420ToBgra(yuv.plane[0].data(), yuv.stride[0], yuv.plane[1].data(), yuv.plane[2].data(), yuv.stride[1], 64, 64,
                   back.plane[0].data(), back.stride[0]);
        int worst = 0;
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(int(back.plane[0][32 * 256 + 32 * 4 + k]) - int(c[k])));
        CHECK(worst <= 3);
    }
    // limited range: black is 16, white 235, as the Windows video processor writes them
    Image white = makeBgra(2, 2), black = makeBgra(2, 2), y;
    for (size_t i = 0; i < white.plane[0].size(); ++i) white.plane[0][i] = 255;
    bgraToI420(white.plane[0].data(), white.stride[0], 2, 2, y);
    CHECK(y.plane[0][0] == 235 && y.plane[1][0] == 128 && y.plane[2][0] == 128);
    bgraToI420(black.plane[0].data(), black.stride[0], 2, 2, y);
    CHECK(y.plane[0][0] == 16);
    Image smooth = makeScene(320, 180, 3), yuv, back = makeBgra(320, 180);
    bgraToI420(smooth.plane[0].data(), smooth.stride[0], 320, 180, yuv);
    i420ToBgra(yuv.plane[0].data(), yuv.stride[0], yuv.plane[1].data(), yuv.plane[2].data(), yuv.stride[1], 320, 180,
               back.plane[0].data(), back.stride[0]);
    const double q = psnr(smooth, back);
    std::printf("colour round trip of a scene: %.1f dB\n", q);
    CHECK(q > 30);
    // an odd size is made even
    Image odd;
    Image src = makeBgra(7, 5);
    bgraToI420(src.plane[0].data(), src.stride[0], 7, 5, odd);
    CHECK(odd.width == 6 && odd.height == 4);
}

void testCodec() {
    const int w = 1280, h = 720, frames = 90;
    CpuEncoderConfig config;
    config.width = w;
    config.height = h;
    config.fps = 60;
    config.bitrate = 8'000'000;
    auto enc = CpuH264Encoder::create(config);
    auto dec = CpuH264Decoder::create();
    CHECK(enc && dec);
    if (!enc || !dec) return;

    Image yuv, shown;
    double encodeMs = 0, decodeMs = 0, worst = 99, total = 0;
    size_t bytes = 0, keyFrames = 0, shownFrames = 0;
    bool firstIsKey = false, firstHasParams = false;
    for (int i = 0; i < frames; ++i) {
        const Image scene = makeScene(w, h, i);
        double t = nowMs();
        bgraToI420(scene.plane[0].data(), scene.stride[0], w, h, yuv);
        std::vector<CpuEncodedFrame> out;
        CHECK(enc->encode(yuv, uint64_t(i) * 16667, i == 45, out));  // a key frame is asked for in the middle
        encodeMs += nowMs() - t;
        for (const auto& f : out) {
            bytes += f.data.size();
            keyFrames += f.keyFrame;
            if (i == 0) {
                firstIsKey = f.keyFrame;
                firstHasParams = hasNal(f.data, 7) && hasNal(f.data, 8);
            }
            if (i == 45) CHECK(f.keyFrame && hasNal(f.data, 7));  // a requested key frame brings its parameters again
            t = nowMs();
            bool failed = false;
            const bool got = dec->decode(f.data.data(), f.data.size(), shown, failed);
            decodeMs += nowMs() - t;
            CHECK(!failed);
            if (got) {
                ++shownFrames;
                const double q = psnr(scene, shown);
                worst = std::min(worst, q);
                total += q;
            }
        }
    }
    CHECK(firstIsKey && firstHasParams);
    CHECK(keyFrames >= 2 && keyFrames <= 4);
    CHECK(shownFrames == static_cast<size_t>(frames));
    CHECK(shown.width == w && shown.height == h);
    std::printf("H.264 %dx%d, %d frames: %.1f kB per frame on average, encode %.1f ms, decode %.1f ms (per frame), PSNR %.1f dB average, %.1f dB worst\n",
                w, h, frames, double(bytes) / frames / 1024, encodeMs / frames, decodeMs / frames, total / double(std::max<size_t>(1, shownFrames)), worst);
    CHECK(total / double(std::max<size_t>(1, shownFrames)) > 30);
    CHECK(worst > 25);
    CHECK(encodeMs / frames < 40);  // fast enough for 25 pictures a second on this computer, at least

    // the bitrate can be changed while running: less data afterwards
    size_t before = 0, after = 0;
    for (int i = 0; i < 30; ++i) {
        std::vector<CpuEncodedFrame> out;
        bgraToI420(makeScene(w, h, 100 + i, true).plane[0].data(), w * 4, w, h, yuv);
        enc->encode(yuv, uint64_t(100 + i) * 16667, false, out);
        for (const auto& f : out) before += f.data.size();
    }
    enc->setBitrate(500'000);
    for (int i = 0; i < 60; ++i) {
        std::vector<CpuEncodedFrame> out;
        bgraToI420(makeScene(w, h, 130 + i, true).plane[0].data(), w * 4, w, h, yuv);
        enc->encode(yuv, uint64_t(130 + i) * 16667, false, out);
        if (i >= 30)
            for (const auto& f : out) after += f.data.size();
    }
    std::printf("after lowering the bitrate to 0.5 Mbit/s: %zu kB per 30 frames instead of %zu kB\n", after / 1024, before / 1024);
    CHECK(after * 2 < before);  // at a twentieth of the rate, clearly less data

    // losing a frame: the decoder must not crash, and a key frame brings the picture back
    {
        auto e = CpuH264Encoder::create(config);
        auto d = CpuH264Decoder::create();
        Image view;
        bool failed = false;
        for (int i = 0; i < 12; ++i) {
            bgraToI420(makeScene(w, h, i).plane[0].data(), w * 4, w, h, yuv);
            std::vector<CpuEncodedFrame> out;
            e->encode(yuv, uint64_t(i) * 16667, false, out);
            if (i == 5) continue;  // lost on the way
            for (const auto& f : out) d->decode(f.data.data(), f.data.size(), view, failed);
        }
        bgraToI420(makeScene(w, h, 20).plane[0].data(), w * 4, w, h, yuv);
        std::vector<CpuEncodedFrame> out;
        e->encode(yuv, 20 * 16667, true, out);
        bool got = false;
        for (const auto& f : out) got = d->decode(f.data.data(), f.data.size(), view, failed);
        CHECK(got && !failed && psnr(makeScene(w, h, 20), view) > 25);
    }

    // damaged data of any kind: no crash, no endless wait
    {
        std::mt19937 gen(5);
        auto d = CpuH264Decoder::create();
        auto e = CpuH264Encoder::create(config);
        bgraToI420(makeScene(w, h, 1).plane[0].data(), w * 4, w, h, yuv);
        std::vector<CpuEncodedFrame> key;
        e->encode(yuv, 0, true, key);
        Image view;
        bool failed = false;
        int survived = 0;
        for (int i = 0; i < 300; ++i) {
            Bytes junk = key.empty() ? Bytes(100, 1) : key[0].data;
            const int kind = i % 4;
            if (kind == 0)
                for (int k = 0; k < 20; ++k) junk[gen() % junk.size()] = static_cast<uint8_t>(gen());
            else if (kind == 1)
                junk.resize(gen() % junk.size());
            else if (kind == 2)
                for (auto& b : junk) b = static_cast<uint8_t>(gen());
            else
                junk.assign(gen() % 64 + 1, 0);
            d->decode(junk.data(), junk.size(), view, failed);
            ++survived;
        }
        CHECK(survived == 300);
        // and the decoder still works afterwards
        bool got = false;
        for (const auto& f : key) got = d->decode(f.data.data(), f.data.size(), view, failed);
        CHECK(got);
    }

    // another size means another encoder; both ends cope
    {
        CpuEncoderConfig small = config;
        small.width = 640;
        small.height = 360;
        auto e = CpuH264Encoder::create(small);
        CHECK(e != nullptr);
        Image view;
        bool failed = false;
        bgraToI420(makeScene(640, 360, 2).plane[0].data(), 640 * 4, 640, 360, yuv);
        std::vector<CpuEncodedFrame> out;
        CHECK(e->encode(yuv, 0, true, out) && !out.empty());
        bool got = false;
        for (const auto& f : out) got = dec->decode(f.data.data(), f.data.size(), view, failed);
        CHECK(got && view.width == 640 && view.height == 360);
        // a picture of the wrong size is refused, not encoded wrongly
        bgraToI420(makeScene(w, h, 1).plane[0].data(), w * 4, w, h, yuv);
        std::vector<CpuEncodedFrame> none;
        CHECK(!e->encode(yuv, 0, false, none));
    }
}
// Turned screens. A square drawn where each turn was seen (on Sway) to put the top left of what the person
// sees must come to the top left; and every pixel must come from the place panelPlace names.
void testTurned() {
    constexpr int w = 320, h = 180;
    // where in the panel the top left of the picture lies, for each transform: right edge, bottom edge
    constexpr bool right[8] = {false, false, true, true, true, false, false, true};
    constexpr bool bottom[8] = {false, true, true, false, false, false, true, true};
    for (int t = 0; t < 8; ++t) {
        Image panel = makeBgra(w, h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint8_t* p = panel.plane[0].data() + static_cast<size_t>(y) * panel.stride[0] + x * 4;
                p[0] = static_cast<uint8_t>(x), p[1] = static_cast<uint8_t>(y), p[2] = static_cast<uint8_t>(x >> 8), p[3] = 255;
            }
        Image up;
        uprightBgra(panel, t, up);
        const bool quarter = t % 2 == 1;
        check(up.width == (quarter ? h : w) && up.height == (quarter ? w : h), "size of a turned picture");
        int px = -1, py = -1;
        panelPlace(t, w, h, 0, 0, px, py);
        check(px == (right[t] ? w - 1 : 0) && py == (bottom[t] ? h - 1 : 0), "corner of a turned picture");
        bool same = true;
        for (int y = 0; y < up.height && same; ++y)
            for (int x = 0; x < up.width && same; ++x) {
                panelPlace(t, w, h, x, y, px, py);
                same = px >= 0 && px < w && py >= 0 && py < h &&
                       std::memcmp(up.plane[0].data() + static_cast<size_t>(y) * up.stride[0] + x * 4,
                                   panel.plane[0].data() + static_cast<size_t>(py) * panel.stride[0] + px * 4, 4) == 0;
            }
        check(same, "pixels of a turned picture");
        // a quarter turn, not a mirror image, for 0..3: one step right and one step down keep their hand
        int ax = 0, ay = 0, bx = 0, by = 0, ox = 0, oy = 0;
        panelPlace(t, w, h, 10, 10, ox, oy);
        panelPlace(t, w, h, 11, 10, ax, ay);
        panelPlace(t, w, h, 10, 11, bx, by);
        check(((ax - ox) * (by - oy) - (ay - oy) * (bx - ox)) == (t < 4 ? 1 : -1), "hand of a turned picture");
    }
}
#ifdef FD_HAVE_NVENC
// The encoder of an NVIDIA card, read back with the software decoder, and both timed on the same
// pictures. Skipped where there is no such card.
void testCard() {
    for (const auto& [w, h] : {std::pair{1280, 720}, std::pair{1920, 1080}, std::pair{2560, 1440}}) {
        CpuEncoderConfig config;
        config.width = w;
        config.height = h;
        config.bitrate = w * h * 5;
        auto card = createNvencEncoder(config);
        if (!card) {
            std::printf("no NVIDIA encoder here: skipped\n");
            return;
        }
        auto cpu = CpuH264Encoder::create(config);
        for (H264Encoder* enc : {static_cast<H264Encoder*>(card.get()), static_cast<H264Encoder*>(cpu.get())}) {
            auto dec = CpuH264Decoder::create();
            Image yuv, shown;
            double ms = 0, total = 0, worst = 99;
            size_t bytes = 0;
            int pictures = 0;
            for (int i = 0; i < 90; ++i) {
                const Image scene = makeScene(w, h, i);
                bgraToI420(scene.plane[0].data(), scene.stride[0], w, h, yuv);
                std::vector<CpuEncodedFrame> out;
                const double t = nowMs();
                CHECK(enc->encode(yuv, uint64_t(i) * 16667, i == 45, out));
                ms += nowMs() - t;
                if (i == 0) CHECK(out.size() == 1 && out[0].keyFrame && hasNal(out[0].data, 7) && hasNal(out[0].data, 8));
                if (i == 45) CHECK(out.size() == 1 && out[0].keyFrame && hasNal(out[0].data, 7));
                for (const auto& f : out) {
                    bytes += f.data.size();
                    bool failed = false;
                    if (dec->decode(f.data.data(), f.data.size(), shown, failed)) {
                        const double q = psnr(scene, shown);
                        worst = std::min(worst, q);
                        total += q;
                        ++pictures;
                    }
                    CHECK(!failed);
                }
            }
            CHECK(pictures == 90);
            CHECK(total / std::max(pictures, 1) > 30 && worst > 25);
            std::printf("%dx%d %s: encode %.2f ms, %.1f kB per frame, PSNR %.1f dB average, %.1f dB worst\n", w, h,
                        enc->name().c_str(), ms / 90, double(bytes) / 90 / 1024, total / std::max(pictures, 1), worst);
        }
        size_t before = 0, after = 0;
        for (int i = 0; i < 90; ++i) {
            if (i == 30) card->setBitrate(1'000'000);
            Image yuv;
            bgraToI420(makeScene(w, h, 100 + i, true).plane[0].data(), w * 4, w, h, yuv);
            std::vector<CpuEncodedFrame> out;
            CHECK(card->encode(yuv, uint64_t(100 + i) * 16667, false, out));
            for (const auto& f : out) {
                if (i < 30) before += f.data.size();
                if (i >= 60) after += f.data.size();
            }
        }
        std::printf("  after lowering to 1 Mbit/s: %zu kB per 30 frames instead of %zu kB\n", after / 1024, before / 1024);
        CHECK(after * 2 < before);
    }
}
#endif
}  // namespace

int main() {
    testColour();
    testTurned();
    testCodec();
#ifdef FD_HAVE_NVENC
    testCard();
#endif
    std::printf("%d checks, %d failure%s\n", gChecks, gFailures, gFailures == 1 ? "" : "s");
    return gFailures ? 1 : 0;
}
