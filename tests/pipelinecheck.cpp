// The video of the program on Linux from one end to the other in one process, against an X server
// (for example Xvfb): the host pipeline captures the screen and encodes it, the frames are cut into
// packets as a session does, and the receiver puts them together and decodes them.
//
//   Xvfb :77 -screen 0 1280x720x24 &
//   DISPLAY=:77 felidesk_pipelinecheck
#include <X11/Xlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#include "core/log.h"
#include "video/host_pipeline.h"
#include "video/receiver.h"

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

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

template <class F>
bool waitFor(F&& done, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (done()) return true;
        sleepMs(10);
    }
    return done();
}

// The window whose colour changes: it is what the screen shows.
struct Painter {
    ::Display* x = XOpenDisplay(nullptr);
    Window win = 0;
    unsigned long colour = 0;
    std::atomic<bool> stop{false};
    std::thread thread;
    void start() {
        win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, DisplayWidth(x, 0), DisplayHeight(x, 0), 0, 0, 0x202020);
        XSetWindowAttributes a{};
        a.override_redirect = True;
        XChangeWindowAttributes(x, win, CWOverrideRedirect, &a);
        XMapRaised(x, win);
        XSync(x, False);
    }
    void paint(unsigned long rgb) {
        colour = rgb;
        XSetWindowBackground(x, win, rgb);
        XClearWindow(x, win);
        XSync(x, False);
    }
    // a block that moves, so that pictures keep changing
    void animate() {
        thread = std::thread([this] {
            GC gc = XCreateGC(x, win, 0, nullptr);
            int step = 0;
            while (!stop) {
                XSetForeground(x, gc, 0x2060F0);
                XFillRectangle(x, win, gc, 50 + (step * 9) % 900, 80 + (step * 5) % 400, 160, 90);
                XSync(x, False);
                XSetForeground(x, gc, colour);
                XFillRectangle(x, win, gc, 50 + ((step - 3) * 9) % 900, 80 + ((step - 3) * 5) % 400, 160, 90);
                ++step;
                sleepMs(16);
            }
            XFreeGC(x, gc);
        });
    }
    ~Painter() {
        stop = true;
        if (thread.joinable()) thread.join();
        if (x) XCloseDisplay(x);
    }
};

// Cuts a frame into packets as a session does and hands them over, optionally losing some.
struct Link {
    VideoReceiver* receiver = nullptr;
    std::atomic<uint32_t> frameId{0};
    std::atomic<int> dropChunkOfFrame{-1};  // the chunk 0 of this frame number is lost
    std::atomic<int> framesSent{0}, keyFrames{0};
    std::atomic<size_t> bytes{0};
    std::atomic<int> width{0}, height{0};
    uint32_t send(const EncodedFrame& f, int w, int h, Codec codec, uint64_t captureUs) {
        VideoChunkHeader hd{};
        hd.magic = 'V';
        hd.flags = f.keyFrame ? kVideoKeyFrame : 0;
        hd.codec = static_cast<uint8_t>(codec);
        hd.frameId = ++frameId;
        hd.frameBytes = static_cast<uint32_t>(f.data.size());
        hd.chunks = static_cast<uint16_t>((f.data.size() + kVideoChunkPayload - 1) / kVideoChunkPayload);
        hd.captureUs = captureUs;
        hd.width = static_cast<uint16_t>(w);
        hd.height = static_cast<uint16_t>(h);
        width = w;
        height = h;
        ++framesSent;
        keyFrames += f.keyFrame;
        bytes += f.data.size();
        for (uint16_t i = 0; i < hd.chunks; ++i) {
            hd.chunk = i;
            if (static_cast<int>(hd.frameId) == dropChunkOfFrame.load() && i == 0) continue;
            const size_t offset = static_cast<size_t>(i) * kVideoChunkPayload;
            const size_t n = std::min(kVideoChunkPayload, f.data.size() - offset);
            std::vector<uint8_t> packet(sizeof hd + n);
            std::memcpy(packet.data(), &hd, sizeof hd);
            std::memcpy(packet.data() + sizeof hd, f.data.data() + offset, n);
            receiver->push(packet.data(), packet.size());
        }
        return hd.frameId;
    }
};

// B, G, R of the middle of a picture that is mostly one colour
bool pictureIs(const Image& img, unsigned long rgb, int tolerance) {
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    // the corner at the bottom right is far from the moving block
    const uint8_t* p = img.plane[0].data() + static_cast<size_t>(img.height - 20) * img.stride[0] + (img.width - 20) * 4;
    return std::abs(p[2] - r) <= tolerance && std::abs(p[1] - g) <= tolerance && std::abs(p[0] - b) <= tolerance;
}
}  // namespace

int main() {
    ::Display* probe = XOpenDisplay(nullptr);
    if (!probe) {
        std::printf("no X server to check against (is DISPLAY set?)\n");
        return 2;
    }
    const int screenW = DisplayWidth(probe, 0), screenH = DisplayHeight(probe, 0);
    XCloseDisplay(probe);

    Painter painter;
    painter.start();
    painter.paint(0x30A050);
    painter.animate();

    Link link;
    std::atomic<int> shown{0};
    std::atomic<int> keyRequests{0}, losses{0};
    std::atomic<int> cursorUpdates{0}, monitorReports{0};
    std::atomic<int> reportedMonitors{0};
    std::unique_ptr<HostPipeline> pipeline;
    VideoReceiver receiver([&] { ++keyRequests; if (pipeline) pipeline->requestKeyFrame(); }, [&] { ++losses; if (pipeline) pipeline->reportLoss(); },
                           [&](uint32_t frame, uint64_t) { if (pipeline) pipeline->acknowledged(frame); });
    link.receiver = &receiver;
    receiver.setOutput([&] { ++shown; });
    receiver.setClockOffset(0);  // one clock

    HostPipeline::Callbacks cb;
    cb.frame = [&](const EncodedFrame& f, int w, int h, Codec c, uint64_t us) { return link.send(f, w, h, c, us); };
    cb.cursor = [&](const CursorState&, bool) { ++cursorUpdates; };
    cb.backlog = [] { return size_t(0); };
    cb.monitors = [&](const std::vector<MonitorInfo>& m, int) {
        ++monitorReports;
        reportedMonitors = static_cast<int>(m.size());
    };
    cb.error = [](const std::string& e) { std::printf("pipeline error: %s\n", e.c_str()); };
    StreamSettings settings;
    settings.fps = 30;
    pipeline = std::make_unique<HostPipeline>(settings, std::move(cb));

    // ---- pictures arrive
    CHECK(waitFor([&] { return shown.load() >= 20; }, 15000));
    CHECK(monitorReports >= 1 && reportedMonitors >= 1);
    CHECK(link.keyFrames >= 1);
    {
        Image got;
        CHECK(receiver.withFrame([&](const Image& img) { got.width = img.width; got.height = img.height; got.plane[0] = img.plane[0]; got.stride[0] = img.stride[0]; }));
        CHECK(got.width == (screenW & ~1) && got.height == (screenH & ~1));
        CHECK(pictureIs(got, 0x30A050, 12));  // the green of the screen, seen through capture, H.264 and back
    }
    sleepMs(1500);
    const PipelineStats st = pipeline->stats();
    const ReceiverStats rs = receiver.stats();
    std::printf("host: %s, capture %s, %dx%d at %d fps, %d kbit/s target, encoding %.1f ms, sending %.1f frames/s\n",
                st.encoder.c_str(), st.capture.c_str(), st.width, st.height, st.fps, st.targetKbps, st.encodeMs, st.sentFps);
    std::printf("viewer: %dx%d, %.1f frames/s, %.0f kbit/s, decoding %.1f ms, delay from capture %.1f ms, %llu frames\n",
                rs.width, rs.height, rs.fps, rs.kbps, rs.decodeMs, rs.latencyMs, static_cast<unsigned long long>(rs.framesDecoded));
    CHECK((st.encoder == "OpenH264" || st.hardware) && st.width == (screenW & ~1) && st.height == (screenH & ~1));
    CHECK(rs.framesDecoded > 20 && rs.fps > 10);
    CHECK(rs.latencyMs >= 0 && rs.latencyMs < 500);  // from capture to picture, in one process
    CHECK(rs.decodeMs < 30);
    CHECK(st.sentFps > 10);
    CHECK(cursorUpdates >= 1);  // the pointer's shape was reported at the start

    // ---- the colour changes: the viewer follows
    painter.paint(0xC03020);
    CHECK(waitFor([&] {
        Image got;
        receiver.withFrame([&](const Image& img) { got.width = img.width; got.height = img.height; got.stride[0] = img.stride[0]; got.plane[0] = img.plane[0]; });
        return !got.empty() && pictureIs(got, 0xC03020, 14);
    }, 5000));

    // ---- a lost packet: the receiver asks for a key frame, and the picture comes back
    const int keysBefore = link.keyFrames;
    const int requestsBefore = keyRequests;
    link.dropChunkOfFrame = static_cast<int>(link.frameId.load()) + 3;
    painter.paint(0x2040C0);
    CHECK(waitFor([&] { return keyRequests.load() > requestsBefore; }, 8000));
    CHECK(waitFor([&] { return link.keyFrames.load() > keysBefore; }, 8000));
    CHECK(waitFor([&] {
        Image got;
        receiver.withFrame([&](const Image& img) { got.width = img.width; got.height = img.height; got.stride[0] = img.stride[0]; got.plane[0] = img.plane[0]; });
        return !got.empty() && pictureIs(got, 0x2040C0, 14);
    }, 8000));
    std::printf("a lost packet: %d key frame request(s), %d loss report(s)\n", keyRequests.load(), losses.load());

    // ---- a smaller size on request
    settings.maxHeight = 360;
    pipeline->update(settings);
    CHECK(waitFor([&] { return link.height == 360; }, 8000));
    CHECK(waitFor([&] {
        bool ok = false;
        receiver.withFrame([&](const Image& img) { ok = img.height == 360 && img.width == (static_cast<int>(screenW * 360.0 / screenH + 0.5) & ~1); });
        return ok;
    }, 8000));
    painter.paint(0x30A050);
    CHECK(waitFor([&] {
        Image got;
        receiver.withFrame([&](const Image& img) { got.width = img.width; got.height = img.height; got.stride[0] = img.stride[0]; got.plane[0] = img.plane[0]; });
        return !got.empty() && got.height == 360 && pictureIs(got, 0x30A050, 14);
    }, 8000));

    // ---- a still screen costs next to nothing
    painter.stop = true;
    if (painter.thread.joinable()) painter.thread.join();
    painter.paint(0x30A050);
    sleepMs(1500);
    const size_t before = link.bytes;
    const int framesBefore = link.framesSent;
    sleepMs(3000);
    const double kbps = double(link.bytes - before) * 8 / 3000.0;
    std::printf("a still screen: %.0f kbit/s, %d frames in 3 s\n", kbps, link.framesSent.load() - framesBefore);
    CHECK(kbps < 400);

    pipeline.reset();
    receiver.clearOutput();
    std::printf("%d checks, %d failure%s\n", gChecks, gFailures, gFailures == 1 ? "" : "s");
    return gFailures ? 1 : 0;
}
