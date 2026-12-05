// FeliDesk test suite: unit tests plus end-to-end sessions between two engines on this
// machine (real capture, encoding, WebRTC transport and decoding).
//
//   felidesk_tests                 run everything that does not touch mouse or keyboard
//   felidesk_tests --input         additionally inject input into a window owned by the test
//   felidesk_tests --perf N        measure a 1080p session for N seconds
//   felidesk_tests --views         save pictures of the chat, drawn outside the screen
//   felidesk_tests --net           also measure delay over simulated narrow lines (minutes)
//   felidesk_tests --quiet         no test window: video tests use whatever moves on screen
//   felidesk_tests --filter NAME   run only tests whose name contains NAME
#include <winsock2.h>
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ws2tcpip.h>

#include <bcrypt.h>
#include <dxgi1_5.h>
#include <knownfolders.h>
#include <mmsystem.h>
#include <objbase.h>
#include <psapi.h>

#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/image.h"
#include "core/log.h"
#include "input/clipboard.h"
#include "files/share.h"
#include "net/relay_policy.h"
#include "input/injector.h"
#include "input/keyboard.h"
#include "input/remote_guard.h"
#include "session/engine.h"
#include "video/convert.h"
#include "video/encoder.h"
#include "video/host_pipeline.h"
#include "video/rate_control.h"
#include "ui/backdrop.h"
#include "ui/panels.h"
#include "ui/session_window.h"
#include "ui/host_windows.h"
#include "ui/snap.h"
#include "ui/changelog.h"
#include "ui/shortcuts.h"
#include "version.h"
#include "ui/remote_policy.h"
#include "ui/window.h"
#include "update/updater.h"
#include "core/json.h"
#include "audio/apps.h"
#include "netsim.h"
#include <opus.h>

using namespace fd;

namespace {

int gChecks = 0, gFailures = 0;
bool gInput = false;
bool gStun = false;
bool gViews = false;
bool gSound = false;
bool gScreen = false;
bool gPointer = false;
bool gNet = false;
bool gQuiet = false;
int gPerfSeconds = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("    FAILED line %d: %s\n", __LINE__, #cond);        \
        }                                                                    \
    } while (0)

#define REQUIRE(cond)                                                        \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("    FAILED (fatal) line %d: %s\n", __LINE__, #cond); \
            return;                                                          \
        }                                                                    \
    } while (0)

bool waitFor(const std::function<bool()>& cond, unsigned ms) {
    const uint64_t end = steadyMs() + ms;
    while (steadyMs() < end) {
        if (cond()) return true;
        Sleep(20);
    }
    return cond();
}

fs::path tempRoot() {
    static fs::path root = [] {
        fs::path p = fs::temp_directory_path() / (L"felidesk-tests-" + std::to_wstring(GetCurrentProcessId()));
        fs::create_directories(p);
        return p;
    }();
    return root;
}

// A window with moving content so that the screen keeps changing during video tests.
class Animation {
public:
    Animation(int width, int height) : width_(width), height_(height), thread_([this] { run(); }) {}
    ~Animation() {
        stop_ = true;
        thread_.join();
    }

private:
    void run() {
        // --quiet shows nothing: the video tests then need something else moving on the screen
        if (gQuiet) {
            while (!stop_) Sleep(10);
            return;
        }
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"FeliDeskTestAnimation";
        RegisterClassW(&wc);
        HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                 L"FeliDesk test", WS_POPUP, 40, 40, width_, height_, nullptr, nullptr, wc.hInstance,
                                 nullptr);
        ShowWindow(w, SW_SHOWNOACTIVATE);
        HDC dc = GetDC(w);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, width_, height_);
        SelectObject(mem, bmp);
        int frame = 0;
        timeBeginPeriod(1);
        uint64_t due = steadyUs();
        while (!stop_) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            RECT all{0, 0, width_, height_};
            FillRect(mem, &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            for (int i = 0; i < 24; ++i) {
                const int x = (frame * (3 + i % 7) + i * 97) % (width_ + 120) - 120;
                const int y = (i * 61 + frame * (i % 3)) % (height_ - 60);
                RECT r{x, y, x + 120, y + 60};
                HBRUSH b = CreateSolidBrush(RGB((i * 53) % 255, (i * 97 + frame) % 255, (i * 29) % 255));
                FillRect(mem, &r, b);
                DeleteObject(b);
            }
            const std::wstring text = L"FeliDesk frame " + std::to_wstring(frame);
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, RGB(255, 255, 255));
            TextOutW(mem, 20, 20, text.c_str(), static_cast<int>(text.size()));
            BitBlt(dc, 0, 0, width_, height_, mem, 0, 0, SRCCOPY);
            ++frame;
            due += 16667;
            const uint64_t now = steadyUs();
            if (due > now) Sleep(static_cast<DWORD>((due - now) / 1000));
            else due = now;
        }
        timeEndPeriod(1);
        DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(w, dc);
        DestroyWindow(w);
    }
    int width_, height_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// ---------------------------------------------------------------- unit tests

void testCrypto() {
    auto a = crypto::Identity::generate();
    auto b = crypto::Identity::generate();
    CHECK(a->publicKey().size() == 64);
    CHECK(a->id().size() == 9);
    CHECK(a->id() == crypto::deviceIdFromPublicKey(a->publicKey()));
    const Bytes sig = a->sign("hello");
    CHECK(crypto::verifySignature(a->publicKey(), "hello", sig));
    CHECK(!crypto::verifySignature(a->publicKey(), "hellp", sig));
    CHECK(!crypto::verifySignature(b->publicKey(), "hello", sig));
    Bytes junk(64, 7);
    CHECK(!crypto::verifySignature(junk, "hello", sig));

    // identity persistence (DPAPI)
    const fs::path file = tempRoot() / L"id" / L"identity.bin";
    auto first = crypto::Identity::loadOrCreate(file);
    auto second = crypto::Identity::loadOrCreate(file);
    CHECK(first->publicKey() == second->publicKey());
    auto raw = readFile(file);
    REQUIRE(raw.has_value());
    (*raw)[raw->size() / 2] ^= 0x55;
    writeFileAtomic(file, raw->data(), raw->size());
    bool threw = false;
    try {
        crypto::Identity::loadOrCreate(file);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);  // a damaged identity is never silently replaced

    // RFC 4231 test case 2
    const auto mac = crypto::hmacSha256("Jefe", 4, "what do ya want for nothing?", 28);
    CHECK(hexEncode(mac.data(), 32) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

void testPake() {
    for (const bool same : {true, false}) {
        crypto::Jpake client(true, "K7MQ2X");
        crypto::Jpake server(false, same ? "K7MQ2X" : "K7MQ2Y");
        const Bytes c1 = client.writeRoundOne();
        REQUIRE(!c1.empty());
        REQUIRE(server.readRoundOne(c1));
        const Bytes s1 = server.writeRoundOne();
        const Bytes s2 = server.writeRoundTwo();
        REQUIRE(!s1.empty() && !s2.empty());
        REQUIRE(client.readRoundOne(s1));
        REQUIRE(client.readRoundTwo(s2));
        const Bytes c2 = client.writeRoundTwo();
        const Bytes ck = client.deriveSecret();
        REQUIRE(server.readRoundTwo(c2));
        const Bytes sk = server.deriveSecret();
        CHECK(!ck.empty() && !sk.empty());
        CHECK((ck == sk) == same);
    }
}

void testEnvelope() {
    auto alice = crypto::Identity::generate();
    auto bob = crypto::Identity::generate();
    auto eve = crypto::Identity::generate();
    net::EnvelopeVerifier v;
    const auto env = net::sealEnvelope(*alice, bob->id(), {{"k", "offer"}, {"sid", "x"}});
    std::string why;
    auto opened = v.open(env, alice->id(), bob->id(), &why);
    CHECK(opened && opened->body.value("k", "") == "offer");
    CHECK(!v.open(env, alice->id(), bob->id(), &why) && why == "replay");
    net::EnvelopeVerifier fresh;
    CHECK(!fresh.open(env, alice->id(), eve->id()));  // addressed to somebody else
    CHECK(!fresh.open(env, eve->id(), bob->id()));    // server lies about the sender
    auto tampered = env;
    tampered["body"] = "{\"k\":\"offer\",\"sid\":\"y\"}";
    CHECK(!fresh.open(tampered, alice->id(), bob->id()));
    auto old = env;
    old["ts"] = unixSeconds() - 3600;
    CHECK(!fresh.open(old, alice->id(), bob->id(), &why) && why == "clock");
    // a different key cannot claim Alice's ID even with a valid signature
    const auto forged = net::sealEnvelope(*eve, bob->id(), {{"k", "offer"}});
    CHECK(!fresh.open(forged, alice->id(), bob->id()));
    CHECK(fresh.open(env, alice->id(), bob->id()).has_value());
}

void testPaths() {
    const fs::path base = L"C:\\base";
    CHECK(safeJoin(base, "a/b.txt").has_value());
    CHECK(safeJoin(base, "cartella con spazi/è.txt").has_value());
    for (const char* bad : {"", "..", "../x", "a/../../x", "/etc", "\\\\server\\share", "C:\\x", "C:x", "a//b", "con",
                            "NUL.txt", "a/com1.log", "file.txt:stream", "trail.", "trail ", "a*b", "a|b", "x\ty"})
        CHECK(!safeJoin(base, bad).has_value());
    CHECK(net::normalizeServerUrl("example.org") == "ws://example.org:21116");
    CHECK(net::normalizeServerUrl("10.0.0.1:99") == "ws://10.0.0.1:99");
    CHECK(net::normalizeServerUrl("2001:db8::1") == "ws://[2001:db8::1]:21116");
    CHECK(net::normalizeServerUrl("wss://x.y:443/path") == "wss://x.y:443");
    CHECK(net::normalizeServerUrl("http://x").empty());
    CHECK(net::serverHost("ws://[2001:db8::1]:21116") == "2001:db8::1");
    auto invite = net::parseInvite(net::makeInvite("192.168.1.5:21116", "abc123"));
    CHECK(invite && invite->url == "ws://192.168.1.5:21116" && invite->key == "abc123");
    CHECK(!net::parseInvite("hello"));
    CHECK(normalizeCode(" k7m-q2x ") == "K7MQ2X");
}

void testConfig() {
    const fs::path dir = tempRoot() / L"config";
    {
        Config c(dir);
        c.update([](Settings& s) {
            s.language = "en";
            s.turnPassword = "relay-secret";
            s.fps = 30;
        });
        c.recordConnection("123456789", "Amico", "cHVi");
        c.setFavorite("123456789", true);
        c.trust({"a2V5", "987654321", "PC", {}, 1, 1});
    }
    Config c(dir);
    CHECK(c.settings().language == "en");
    CHECK(c.settings().turnPassword == "relay-secret");
    CHECK(c.settings().fps == 30);
    CHECK(c.devices().size() == 1 && c.devices()[0].favorite);
    CHECK(c.findTrusted("a2V5").has_value());
    auto text = readFile(dir / L"settings.json");
    REQUIRE(text.has_value());
    const std::string s(text->begin(), text->end());
    CHECK(s.find("relay-secret") == std::string::npos);  // sealed with DPAPI
    CHECK(s.find("987654321") == std::string::npos);
    c.revoke("a2V5");
    CHECK(!c.findTrusted("a2V5"));

    // the access to the whole file system is not proposed unless the owner turns it on
    const fs::path fresh = tempRoot() / L"config-files";
    {
        Config n(fresh);
        CHECK(!n.settings().defaultPermissions.files && !n.settings().unattendedPermissions.files);
        CHECK(n.settings().defaultPermissions.view && n.settings().defaultPermissions.control);
        // a new request is "with control": no audio until the owner says so
        CHECK(ui::presetOf(n.settings().defaultPermissions) == ui::PermissionPreset::Control);
        CHECK(!n.settings().defaultPermissions.audio);
        n.update([](Settings& s) { s.defaultPermissions.files = true; });
    }
    CHECK(Config(fresh).settings().defaultPermissions.files);  // what the owner chose stays
    // settings written up to 1.12.2 say "on" without having been asked: turned off once
    auto older = [&](const char* name, bool unattended) {
        const fs::path dir2 = tempRoot() / name;
        fs::create_directories(dir2);
        const std::string json = std::string(R"({"settings":{"unattendedEnabled":)") + (unattended ? "true" : "false") +
                                 R"(,"defaultPermissions":{"view":true,"control":true,"audio":true,"files":true,"clipboard":true},)" +
                                 R"("unattendedPermissions":{"view":true,"control":true,"audio":true,"files":true,"clipboard":true}}})";
        writeFileAtomic(dir2 / L"settings.json", json.data(), json.size());
        return Config(dir2).settings();
    };
    const Settings idle = older("config-old", false), used = older("config-old-unattended", true);
    CHECK(!idle.defaultPermissions.files && !idle.unattendedPermissions.files && idle.defaultPermissions.control);
    CHECK(!used.defaultPermissions.files && used.unattendedPermissions.files);  // an access in use is not changed
}

void testInputMapping() {
    const RECT primary{0, 0, 2560, 1440}, left{-1920, 0, 0, 1080};
    const RECT desktop{-1920, 0, 2560, 1440};
    auto pixel = [&](POINT p) {
        return POINT{desktop.left + static_cast<LONG>(p.x * double(desktop.right - desktop.left) / 65536.0),
                     desktop.top + static_cast<LONG>(p.y * double(desktop.bottom - desktop.top) / 65536.0)};
    };
    POINT a = pixel(input::toAbsolute(primary, desktop, 0, 0));
    CHECK(a.x == 0 && a.y == 0);
    a = pixel(input::toAbsolute(primary, desktop, 65535, 65535));
    CHECK(a.x == 2559 && a.y == 1439);
    a = pixel(input::toAbsolute(left, desktop, 0, 65535));
    CHECK(a.x == -1920 && a.y == 1079);
}

void testImage() {
    Bitmap b;
    b.width = 3;
    b.height = 2;
    b.bgra = {1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255, 13, 14, 15, 255, 16, 17, 18, 255};
    const Bytes png = encodePng(b);
    CHECK(!png.empty());
    auto back = decodePng(png);
    CHECK(back && back->width == 3 && back->height == 2 && back->bgra == b.bgra);
}

// Encoder and decoder round trip on the real GPU, hardware and software.
void testCodec() {
    const auto device = video::createDevice();
    std::printf("    adapter: %s\n", device.adapterName.c_str());
    for (const auto& n : video::listHardwareEncoders(device, Codec::H264))
        std::printf("    hardware H.264 encoder: %s\n", n.c_str());
    for (const auto& n : video::listHardwareEncoders(device, Codec::Hevc))
        std::printf("    hardware HEVC encoder: %s\n", n.c_str());
    std::printf("    HEVC decoder available: %s\n", video::VideoDecoder::supports(Codec::Hevc) ? "yes" : "no");
    for (const bool hardware : {true, false}) {
        video::EncoderConfig config;
        config.width = 1920;
        config.height = 1080;
        config.allowHardware = hardware;
        auto encoder = video::VideoEncoder::create(device, config);
        auto source = video::createTexture(device.device.Get(), 1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM,
                                           D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        auto nv12 = video::createTexture(device.device.Get(), 1920, 1080, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
        video::Converter converter(device);
        std::vector<uint32_t> pixels(1920 * 1080);
        auto decoder = video::VideoDecoder::create(device, Codec::H264, 1920, 1080);
        int encoded = 0, decoded = 0, keys = 0;
        double encodeMs = 0;
        size_t bytes = 0;
        for (int i = 0; i < 60; ++i) {
            for (int y = 0; y < 1080; ++y)
                for (int x = 0; x < 1920; ++x)
                    pixels[y * 1920 + x] = 0xFF000000u | (((x + i * 8) & 255) << 16) | ((y & 255) << 8) | 64;
            device.context->UpdateSubresource(source.Get(), 0, nullptr, pixels.data(), 1920 * 4, 0);
            converter.toNv12(source.Get(), nv12.Get());
            std::vector<video::EncodedFrame> out;
            const uint64_t start = steadyUs();
            const bool ok = encoder->encode(nv12.Get(), 1000000 + i * 16667, i == 0 || i == 30, out);
            encodeMs += (steadyUs() - start) / 1000.0;
            CHECK(ok);
            if (!ok) break;
            for (auto& f : out) {
                ++encoded;
                bytes += f.data.size();
                keys += f.keyFrame;
                decoder->decode(f.data.data(), f.data.size(), f.timestampUs, [&](const video::DecodedImage& img) {
                    ++decoded;
                    CHECK(img.visible.right - img.visible.left == 1920);
                    CHECK(img.visible.bottom - img.visible.top == 1080);
                });
            }
        }
        std::printf("    %s: %d frames in, %d out, %d decoded, %d key frames, %.2f ms/frame, %zu KiB, decoder %s\n",
                    encoder->name().c_str(), 60, encoded, decoded, keys, encodeMs / 60, bytes / 1024,
                    decoder->hardware() ? "hardware" : "software");
        CHECK(encoded >= 55);
        CHECK(decoded >= 50);
        CHECK(keys >= 2);  // the forced key frame is honoured
    }
    // every other GPU in the machine (for example an integrated one) with its own encoder
    ComPtr<IDXGIFactory1> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    for (UINT i = 0; factory; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
            (desc.AdapterLuid.LowPart == device.adapterLuid.LowPart &&
             desc.AdapterLuid.HighPart == device.adapterLuid.HighPart))
            continue;
        try {
            const auto other = video::createDevice(adapter.Get());
            const auto names = video::listHardwareEncoders(other, Codec::H264);
            if (names.empty()) {
                std::printf("    %s: no hardware H.264 encoder\n", other.adapterName.c_str());
                continue;
            }
            video::EncoderConfig config;
            config.width = 1280;
            config.height = 720;
            auto encoder = video::VideoEncoder::create(other, config);
            auto nv12 = video::createTexture(other.device.Get(), 1280, 720, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
            auto source = video::createTexture(other.device.Get(), 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
            video::Converter converter(other);
            converter.toNv12(source.Get(), nv12.Get());
            int out = 0;
            double ms = 0;
            for (int f = 0; f < 30; ++f) {
                std::vector<video::EncodedFrame> frames;
                const uint64_t start = steadyUs();
                CHECK(encoder->encode(nv12.Get(), 1000000 + f * 16667, f == 0, frames));
                ms += (steadyUs() - start) / 1000.0;
                out += static_cast<int>(frames.size());
            }
            std::printf("    %s: %s (%s), %d of 30 frames out, %.2f ms/frame\n", other.adapterName.c_str(),
                        encoder->name().c_str(), encoder->hardware() ? "hardware" : "software", out, ms / 30);
            CHECK(out >= 25);
        } catch (const std::exception& e) {
            std::printf("    adapter %ls: %s\n", desc.Description, e.what());
        }
    }
}

// Key frames come only when asked for: one that comes by itself is a burst of hundreds of KB that
// holds up the pictures behind it.
void testKeySpacing() {
    const auto device = video::createDevice();
    constexpr int w = 1920, h = 1080, count = 300;
    auto source = video::createTexture(device.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                       D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    auto nv12 = video::createTexture(device.device.Get(), w, h, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
    video::Converter converter(device);
    std::vector<uint32_t> pixels(w * h);
    for (const auto& [hardware, changing] : {std::pair{true, false}, std::pair{true, true}, std::pair{false, true}}) {
        video::EncoderConfig config;
        config.width = w;
        config.height = h;
        config.fps = 60;
        config.allowHardware = hardware;
        config.bitrate = 10'000'000;
        auto encoder = video::VideoEncoder::create(device, config);
        std::string keys;
        int unasked = 0, out = 0;
        for (int i = 0; i < count; ++i) {
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    pixels[y * w + x] = 0xFF000000u | (((x + i * 8) & 255) << 16) | (((y + i) & 255) << 8) | 64;
            device.context->UpdateSubresource(source.Get(), 0, nullptr, pixels.data(), w * 4, 0);
            converter.toNv12(source.Get(), nv12.Get());
            if (changing && i % 20 == 10) encoder->setBitrate(i % 40 == 10 ? 8'000'000 : 12'000'000);
            std::vector<video::EncodedFrame> frames;
            CHECK(encoder->encode(nv12.Get(), 1000000 + i * 16667, i == 0, frames));
            for (const auto& f : frames) {
                if (f.keyFrame) {
                    keys += " " + std::to_string(out) + "(" + std::to_string(f.data.size() / 1024) + " KB)";
                    unasked += out != 0;
                }
                ++out;
            }
        }
        std::printf("    %s, bitrate %s: %d pictures, key frames at%s\n", encoder->name().c_str(),
                    changing ? "changed every 20 pictures" : "steady", out, keys.c_str());
        CHECK(unasked == 0);
    }
}

// What each stage of a picture costs on this computer's GPU, from the colours there to the colours
// here, without showing anything: pictures spaced like a real stream, so the GPU is as awake as it
// would be. The decoder must give every picture back at once: one held back is a frame of delay.
void testLatencyChain() {
    const auto there = video::createDevice();
    const auto here = video::createDevice();
    auto pause = [](uint64_t until) {
        while (steadyUs() < until) Sleep(1);
    };
    auto wait = [](const video::Device& d) {  // until the GPU has done what it was told
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
        ComPtr<ID3D11Query> query;
        d.device->CreateQuery(&q, &query);
        d.context->End(query.Get());
        d.context->Flush();
        BOOL done = FALSE;
        while (d.context->GetData(query.Get(), &done, sizeof done, 0) == S_FALSE) SwitchToThread();
    };
    auto middle = [](std::vector<double> v, double where) {
        if (v.empty()) return -1.0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<size_t>(v.size() * where))];
    };
    timeBeginPeriod(1);
    for (const auto& [w, h] : {std::pair{1920, 1080}, std::pair{2560, 1440}}) {
        for (const int fps : {60, 120}) {
            video::EncoderConfig config;
            config.width = w;
            config.height = h;
            config.fps = fps;
            config.bitrate = static_cast<int>(w * h * 60 * 0.085);
            auto encoder = video::VideoEncoder::create(there, config);
            std::vector<ComPtr<ID3D11Texture2D>> sources;
            std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
            for (int s = 0; s < 8; ++s) {  // blocks of "text" that move: a picture with detail
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const unsigned cell = ((x + s * 24) / 9) * 2654435761u ^ ((y / 16) * 40503u);
                        const bool ink = (cell >> 7 & 1) && (x + s * 24) % 9 < 6 && y % 16 < 11;
                        pixels[static_cast<size_t>(y) * w + x] = ink ? 0xFFD8D8E0u : 0xFF201A28u + ((y / 200) << 4);
                    }
                sources.push_back(video::createTexture(there.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                       D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE));
                there.context->UpdateSubresource(sources.back().Get(), 0, nullptr, pixels.data(), w * 4, 0);
            }
            auto nv12 = video::createTexture(there.device.Get(), w, h, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
            video::Converter colours(there), back(here);
            auto decoder = video::VideoDecoder::create(here, Codec::H264, w, h);
            auto copy = video::createTexture(here.device.Get(), w, h, DXGI_FORMAT_NV12,
                                             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
            auto screen = video::createTexture(here.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                               D3D11_BIND_RENDER_TARGET);
            std::vector<double> encode, decode, draw, all;
            int held = 0, sent = 0, shown = 0;
            uint64_t due = steadyUs();
            for (int i = 0; i < 240; ++i) {
                due += 1'000'000 / fps;
                pause(due);
                const uint64_t start = steadyUs();
                colours.toNv12(sources[i % sources.size()].Get(), nv12.Get());
                std::vector<video::EncodedFrame> frames;
                CHECK(encoder->encode(nv12.Get(), 1000000 + i * 16667, i == 0, frames));
                const uint64_t encoded = steadyUs();
                bool current = false;
                for (const auto& f : frames) {
                    ++sent;
                    decoder->decode(f.data.data(), f.data.size(), f.timestampUs, [&](const video::DecodedImage& img) {
                        const uint64_t decoded = steadyUs();
                        D3D11_BOX box{static_cast<UINT>(img.visible.left), static_cast<UINT>(img.visible.top), 0,
                                      static_cast<UINT>(img.visible.right), static_cast<UINT>(img.visible.bottom), 1};
                        here.context->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, img.texture, img.subresource, &box);
                        RECT all2{0, 0, w, h};
                        const float bg[4] = {0, 0, 0, 1};
                        back.toRgb(copy.Get(), all2, screen.Get(), all2, bg);
                        wait(here);
                        ++shown;
                        current = img.timestampUs == f.timestampUs;
                        held += !current;
                        if (i >= 60 && current) {
                            encode.push_back((encoded - start) / 1000.0);
                            decode.push_back((decoded - encoded) / 1000.0);
                            draw.push_back((steadyUs() - decoded) / 1000.0);
                            all.push_back((steadyUs() - start) / 1000.0);
                        }
                    });
                }
            }
            std::printf("    %dx%d at %d: colours+encoding %.2f/%.2f ms, decoding %.2f/%.2f, drawing %.2f/%.2f, all "
                        "%.2f/%.2f (median/95%%); %d encoded, %d shown, %d held back, decoder %s\n",
                        w, h, fps, middle(encode, .5), middle(encode, .95), middle(decode, .5), middle(decode, .95),
                        middle(draw, .5), middle(draw, .95), middle(all, .5), middle(all, .95), sent, shown, held,
                        decoder->hardware() ? "hardware" : "software");
            CHECK(sent >= 230);
            CHECK(held <= 1);
        }
    }
    timeEndPeriod(1);
}

// How long a drawn picture takes to reach the screen, for the ways a window can hand it over. It
// shows a dim window for a few seconds (the whole screen for the last ones): only with --perf.
void testPresentLatency() {
    if (!gPerfSeconds) {
        std::printf("    skipped (it shows a window: run with --perf SECONDS)\n");
        return;
    }
    const auto device = video::createDevice();
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    REQUIRE(SUCCEEDED(device.device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))));
    BOOL tearing = FALSE;
    ComPtr<IDXGIFactory5> five;
    if (SUCCEEDED(factory.As(&five)))
        five->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing);
    std::printf("    tearing allowed by the system: %s\n", tearing ? "yes" : "no");
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FeliDeskTestPresent";
    RegisterClassW(&wc);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    auto ticks = [] {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    };
    timeBeginPeriod(1);
    for (const bool whole : {false, true}) {
        for (const int way : {0, 1, 2}) {  // composed pictures in turn; one that may tear; with a queue of one too
            if (way >= 1 && !tearing) continue;
            const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
            const int w = whole ? sw : 640, h = whole ? sh : 360;
            HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                          L"FeliDesk test", WS_POPUP, whole ? 0 : sw - w - 40, whole ? 0 : sh - h - 80,
                                          w, h, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(window, SW_SHOWNOACTIVATE);
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = w;
            desc.Height = h;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.Scaling = DXGI_SCALING_NONE;
            if (way == 2) desc.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            if (way >= 1) desc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
            ComPtr<IDXGISwapChain1> swap;
            REQUIRE(SUCCEEDED(factory->CreateSwapChainForHwnd(device.device.Get(), window, &desc, nullptr, nullptr, &swap)));
            HANDLE ready = nullptr;
            ComPtr<IDXGISwapChain2> two;
            if (way == 2 && SUCCEEDED(swap.As(&two))) {
                two->SetMaximumFrameLatency(1);
                ready = two->GetFrameLatencyWaitableObject();
            }
            std::map<UINT, LONGLONG> given;
            std::vector<double> shown, held;
            UINT last = 0;
            const int frames = 60 * std::clamp(gPerfSeconds, 2, 6);
            uint64_t due = steadyUs();
            for (int i = 0; i < frames; ++i) {
                due += 16667 + (i % 7) * 211 - 633;  // never in step with the screen
                while (steadyUs() < due) {
                    MSG m;
                    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
                    DXGI_FRAME_STATISTICS s{};
                    if (SUCCEEDED(swap->GetFrameStatistics(&s)) && s.PresentCount != last) {
                        last = s.PresentCount;
                        const auto found = given.find(last);
                        if (found != given.end() && i > 30)
                            shown.push_back((s.SyncQPCTime.QuadPart - found->second) * 1000.0 / frequency.QuadPart);
                    }
                    Sleep(1);
                }
                const LONGLONG start = ticks();
                if (ready) WaitForSingleObject(ready, 100);
                ComPtr<ID3D11Texture2D> back;
                ComPtr<ID3D11RenderTargetView> view;
                if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back))) ||
                    FAILED(device.device->CreateRenderTargetView(back.Get(), nullptr, &view)))
                    break;
                const float shade = 0.08f + (i % 60) * 0.001f;
                const float colour[4] = {shade, shade, shade + 0.03f, 1};
                device.context->ClearRenderTargetView(view.Get(), colour);
                const LONGLONG at = ticks();
                DXGI_PRESENT_PARAMETERS params{};
                swap->Present1(0, way >= 1 ? DXGI_PRESENT_ALLOW_TEARING : 0, &params);
                held.push_back((ticks() - start) * 1000.0 / frequency.QuadPart);
                UINT id = 0;
                if (SUCCEEDED(swap->GetLastPresentCount(&id))) given[id] = at;
            }
            auto middle = [](std::vector<double> v, double where) {
                if (v.empty()) return -999.0;
                std::sort(v.begin(), v.end());
                return v[std::min(v.size() - 1, static_cast<size_t>(v.size() * where))];
            };
            DXGI_FRAME_STATISTICS_MEDIA media{};
            ComPtr<IDXGISwapChainMedia> composed;
            int mode = -1;
            if (SUCCEEDED(swap.As(&composed)) && SUCCEEDED(composed->GetFrameStatisticsMedia(&media)))
                mode = static_cast<int>(media.CompositionMode);
            std::printf("    %s, %s: to the screen %.2f/%.2f ms (median/95%%, %zu pictures), handing over %.2f/%.2f ms, "
                        "shown %s\n",
                        whole ? "whole screen" : "window",
                        way == 0 ? "in turn" : way == 1 ? "may tear" : "may tear, queue of one", middle(shown, .5),
                        middle(shown, .95), shown.size(), middle(held, .5), middle(held, .95),
                        mode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED ? "through the compositor"
                        : mode == DXGI_FRAME_PRESENTATION_MODE_OVERLAY ? "on an overlay plane"
                        : mode == DXGI_FRAME_PRESENTATION_MODE_NONE ? "directly" : "(unknown)");
            CHECK(!held.empty());
            if (ready) CloseHandle(ready);
            swap.Reset();
            device.context->ClearState();
            device.context->Flush();
            DestroyWindow(window);
        }
    }
    timeEndPeriod(1);
}

// What a change on this screen takes to leave as a picture when it comes right after another one,
// as typing does: found by looking inside the pictures sent. It shows a small square: only with --perf.
void testChangeToSend() {
    if (!gPerfSeconds) {
        std::printf("    skipped (it shows a small window: run with --perf SECONDS)\n");
        return;
    }
    const auto monitors = video::enumerateMonitors();
    REQUIRE(!monitors.empty());
    const RECT screen = monitors[0].rect;
    constexpr int side = 96;
    const int left = screen.right - side - 24, top = screen.top + 24;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FeliDeskTestSquare";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"",
                                  WS_POPUP, left, top, side, side, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    auto serve = [](uint64_t until) {
        do {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            Sleep(1);
        } while (steadyUs() < until);
    };
    auto paint = [&](bool light) {
        HDC dc = GetDC(window);
        RECT all{0, 0, side, side};
        HBRUSH brush = CreateSolidBrush(light ? RGB(200, 200, 200) : RGB(40, 40, 40));
        FillRect(dc, &all, brush);
        DeleteObject(brush);
        ReleaseDC(window, dc);
        GdiFlush();
    };
    for (const int fps : {60, 120, 144}) {
        struct Sent {
            video::EncodedFrame frame;
            uint64_t at;
            int width, height;
        };
        std::mutex mutex;
        std::vector<Sent> sent;
        std::vector<std::pair<uint64_t, bool>> painted;
        timeBeginPeriod(1);
        paint(false);
        serve(steadyUs() + 300000);
        {
            video::HostPipeline::Callbacks callbacks;
            callbacks.frame = [&](const video::EncodedFrame& f, int w, int h, Codec, uint64_t) {
                std::lock_guard lock(mutex);
                sent.push_back({f, steadyUs(), w, h});
                return static_cast<uint32_t>(sent.size());
            };
            video::StreamSettings settings;
            settings.fps = fps;
            video::HostPipeline pipeline(settings, callbacks);
            serve(steadyUs() + 1500000);
            bool light = false;
            for (int i = 0; i < 25 * std::clamp(gPerfSeconds, 2, 10); ++i) {
                light = !light;
                paint(light);
                painted.push_back({steadyUs(), light});
                serve(steadyUs() + 45000 + (i * 7919 % 90) * 1000);  // 45 to 135 ms later
            }
            serve(steadyUs() + 300000);
        }
        REQUIRE(!sent.empty());
        const auto device = video::createDevice();
        auto decoder = video::VideoDecoder::create(device, Codec::H264, sent[0].width, sent[0].height);
        std::vector<std::pair<uint64_t, bool>> seen;  // when each picture left, and what the square showed in it
        ComPtr<ID3D11Texture2D> staging;
        for (const auto& s : sent) {
            decoder->decode(s.frame.data.data(), s.frame.data.size(), s.frame.timestampUs, [&](const video::DecodedImage& img) {
                D3D11_TEXTURE2D_DESC d{};
                img.texture->GetDesc(&d);
                if (!staging) {
                    d.ArraySize = 1;
                    d.MipLevels = 1;
                    d.BindFlags = 0;
                    d.MiscFlags = 0;
                    d.Usage = D3D11_USAGE_STAGING;
                    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    device.device->CreateTexture2D(&d, nullptr, &staging);
                }
                device.context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, img.texture, img.subresource, nullptr);
                D3D11_MAPPED_SUBRESOURCE map{};
                if (FAILED(device.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
                const int x = (left - screen.left + side / 2) * s.width / (screen.right - screen.left);
                const int y = (top - screen.top + side / 2) * s.height / (screen.bottom - screen.top);
                const uint8_t luma = static_cast<const uint8_t*>(map.pData)[static_cast<size_t>(y) * map.RowPitch + x];
                seen.push_back({s.at, luma > 110});
                device.context->Unmap(staging.Get(), 0);
            });
        }
        std::vector<double> delays;
        for (const auto& [at, light] : painted)
            for (const auto& [left_, shows] : seen)
                if (left_ >= at && shows == light) {
                    if (left_ - at < 100000) delays.push_back((left_ - at) / 1000.0);
                    break;
                }
        std::sort(delays.begin(), delays.end());
        REQUIRE(!delays.empty());
        const double seconds = (sent.back().at - sent.front().at) / 1e6;
        std::printf("    at %d: change to picture leaving: %.1f ms median, %.1f at 95%%, %.1f worst (%zu of %zu changes found; "
                    "%.0f pictures per second sent)\n",
                    fps, delays[delays.size() / 2], delays[delays.size() * 95 / 100], delays.back(), delays.size(),
                    painted.size(), sent.size() / seconds);
        CHECK(delays.size() > painted.size() * 9 / 10);
    }
    DestroyWindow(window);
    timeEndPeriod(1);
}

void testAudio() {
    std::atomic<int> packets{0};
    std::atomic<size_t> bytes{0};
    audio::AudioPlayer player;
    player.setMuted(true);
    {
        audio::AudioSender sender([&](const Bytes& p) {
            ++packets;
            bytes += p.size();
            player.push(p.data(), p.size());
        });
        // Windows only delivers loopback data while something plays; the system sound is enough.
        Sleep(300);
        for (int i = 0; i < 3; ++i) {
            PlaySoundW(L"SystemAsterisk", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
            Sleep(500);
        }
    }
    std::printf("    captured %d Opus packets (%zu bytes), played %llu\n", packets.load(), bytes.load(),
                static_cast<unsigned long long>(player.packetsPlayed()));
    if (packets == 0)
        std::printf("    note: no loopback audio (no output device or system sounds disabled)\n");
    else
        CHECK(player.packetsPlayed() > 0);
}

void testClipboard() {
    // Preserve a textual clipboard; skip when it holds anything that could not be restored.
    std::wstring saved;
    if (!OpenClipboard(nullptr)) return;
    const bool empty = CountClipboardFormats() == 0;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto p = static_cast<const wchar_t*>(GlobalLock(h))) {
            saved = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (!empty && saved.empty()) {
        std::printf("    skipped: the clipboard holds non-text data that the test will not overwrite\n");
        return;
    }
    {
        std::mutex m;
        std::string seen;
        input::ClipboardSync watcher([&](const input::ClipboardData& d) {
            std::lock_guard lock(m);
            seen = d.text;
        });
        input::ClipboardSync writer([](const input::ClipboardData&) {});
        writer.apply({"FeliDesk clipboard àèì ✓", {}});
        CHECK(waitFor([&] {
            std::lock_guard lock(m);
            return seen == "FeliDesk clipboard àèì ✓";
        }, 3000));
    }
    {
        input::ClipboardSync restore([](const input::ClipboardData&) {});
        if (!saved.empty()) {
            restore.apply({narrow(saved), {}});
            Sleep(400);
        } else if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            CloseClipboard();
        }
    }
}

// The fallback path: GDI capture and the software encoder, decoded back on the viewer side.
void testFallbackPipeline() {
    Animation animation(640, 360);
    const auto device = video::createDevice();
    std::atomic<int> decodedKeys{0};
    video::VideoReceiver receiver([] {}, [] {});
    std::atomic<int> shown{0};
    receiver.setOutput(device, [&] { ++shown; });
    std::atomic<int> sent{0};
    uint32_t id = 0;
    video::StreamSettings settings;
    settings.forceGdi = true;
    settings.allowHardware = false;
    settings.maxHeight = 720;
    video::HostPipeline::Callbacks cb;
    cb.frame = [&](const video::EncodedFrame& f, int w, int h, Codec codec, uint64_t at) {
        VideoChunkHeader head{};
        head.magic = 'V';
        head.flags = f.keyFrame ? kVideoKeyFrame : 0;
        head.codec = static_cast<uint8_t>(codec);
        head.frameId = ++id;
        head.frameBytes = static_cast<uint32_t>(f.data.size());
        head.chunks = static_cast<uint16_t>((f.data.size() + kVideoChunkPayload - 1) / kVideoChunkPayload);
        head.captureUs = at;
        head.width = static_cast<uint16_t>(w);
        head.height = static_cast<uint16_t>(h);
        for (uint16_t i = 0; i < head.chunks; ++i) {
            head.chunk = i;
            const size_t offset = size_t(i) * kVideoChunkPayload;
            const size_t n = std::min(kVideoChunkPayload, f.data.size() - offset);
            Bytes packet(sizeof head + n);
            memcpy(packet.data(), &head, sizeof head);
            memcpy(packet.data() + sizeof head, f.data.data() + offset, n);
            receiver.push(packet.data(), packet.size());
        }
        ++sent;
        return head.frameId;
    };
    video::PipelineStats stats;
    {
        video::HostPipeline pipeline(settings, std::move(cb));
        Sleep(4000);
        stats = pipeline.stats();
    }
    Sleep(300);
    std::printf("    %s + %s: %d frames sent, %d shown, %.1f fps, encode %.1f ms\n", stats.capture.c_str(),
                stats.encoder.c_str(), sent.load(), shown.load(), stats.sentFps, stats.encodeMs);
    CHECK(stats.capture == "GDI");
    CHECK(!stats.hardware);
    CHECK(sent > 40);
    CHECK(shown > 30);
    receiver.clearOutput();
}

// Contacts the configured public STUN server; the detected address is not printed.
void testStun() {
    if (!gStun) {
        std::printf("    skipped (run with --stun; sends one STUN request to stun.l.google.com)\n");
        return;
    }
    const std::string address = net::detectPublicAddress(Settings{}.stunServer, 8000);
    std::printf("    public IPv4 address discovered: %s\n", address.empty() ? "no" : "yes");
    CHECK(!address.empty());
}

// ---------------------------------------------------------------- end to end

struct Pair {
    std::unique_ptr<Engine> host, viewer;
    video::Device device;
    std::atomic<int> frames{0};
    std::atomic<int> locks{0};  // times a computer asked to be locked: none of them really is
    uint16_t port = 0;

    static std::unique_ptr<Pair> create(const std::wstring& name, const std::function<void(Settings&)>& viewerTweak = {}) {
        auto p = std::make_unique<Pair>();
        const fs::path dir = tempRoot() / name;
        p->port = static_cast<uint16_t>(23000 + crypto::randomBelow(2000));
        p->host = std::make_unique<Engine>(dir / L"host");
        p->viewer = std::make_unique<Engine>(dir / L"viewer");
        p->host->setLocker([raw = p.get()] { ++raw->locks; });
        p->viewer->setLocker([raw = p.get()] { ++raw->locks; });
        p->host->config().update([&](Settings& s) {
            s.hostServer = true;
            s.serverPort = p->port;
            s.stunServer = "";
            s.deviceName = "Host di prova";
            s.syncClipboard = false;
            s.renewCodeAfterSession = false;
            s.downloadDir = pathUtf8(dir / L"host-downloads");
        });
        p->host->start();
        if (!waitFor([&] { return p->host->network().status == net::ServerStatus::Online; }, 8000)) return p;
        const std::string key = p->host->config().settings().serverKey;
        p->viewer->config().update([&](Settings& s) {
            s.serverUrl = "127.0.0.1:" + std::to_string(p->port);
            s.serverKey = key;
            s.stunServer = "";
            s.deviceName = "Viewer di prova";
            s.syncClipboard = false;
            s.playAudio = false;
            s.downloadDir = pathUtf8(dir / L"viewer-downloads");
            if (viewerTweak) viewerTweak(s);
        });
        p->viewer->start();
        waitFor([&] { return p->viewer->network().status == net::ServerStatus::Online; }, 8000);
        p->device = video::createDevice();
        return p;
    }
    bool online() const {
        return host->network().status == net::ServerStatus::Online &&
               viewer->network().status == net::ServerStatus::Online;
    }
    std::shared_ptr<ViewerSession> connect(AuthMethod method, const std::string& secret) {
        std::string error;
        auto s = viewer->connect({host->myId(), method, secret, false}, error);
        if (s)
            s->receiver().setOutput(device, [this] { ++frames; });
        else
            std::printf("    connect error: %s\n", error.c_str());
        return s;
    }
    ~Pair() {
        for (auto& v : viewer ? viewer->viewers() : std::vector<std::shared_ptr<ViewerSession>>{})
            v->receiver().clearOutput();
        viewer.reset();
        host.reset();
    }
};

bool waitState(const std::shared_ptr<ViewerSession>& v, ViewerState state, unsigned ms = 20000) {
    const bool ok = waitFor([&] {
        const auto s = v->snapshot().state;
        return s == state || (state != ViewerState::Ended && s == ViewerState::Ended);
    }, ms);
    const auto snap = v->snapshot();
    if (snap.state != state)
        std::printf("    viewer state %d, reason '%s'\n", static_cast<int>(snap.state), snap.endReason.c_str());
    return ok && snap.state == state;
}

bool waitHost(Engine& e, HostState state, unsigned ms = 20000) {
    return waitFor([&] {
        auto h = e.hostSession();
        return h && h->snapshot().state == state;
    }, ms);
}

bool waitNoHost(Engine& e, unsigned ms = 10000) {
    return waitFor([&] { return !e.hostSession(); }, ms);
}

void testServerKey() {
    auto pair = Pair::create(L"key", [](Settings& s) { s.serverKey = "wrong-key"; });
    CHECK(pair->host->network().status == net::ServerStatus::Online);
    CHECK(waitFor([&] { return pair->viewer->network().error == "key"; }, 5000));
}

void testSessionApproval() {
    auto pair = Pair::create(L"approval");
    REQUIRE(pair->online());
    // unknown ID
    std::string error;
    auto nobody = pair->viewer->connect({"100000001", AuthMethod::Ask, "", false}, error);
    REQUIRE(nobody != nullptr);
    CHECK(waitState(nobody, ViewerState::Ended));
    CHECK(nobody->snapshot().endReason == "offline");
    CHECK(!pair->viewer->connect({"12345", AuthMethod::Ask, "", false}, error) && error == "badid");
    CHECK(!pair->viewer->connect({pair->viewer->myId(), AuthMethod::Ask, "", false}, error) && error == "self");

    // rejected request
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    REQUIRE(waitState(v, ViewerState::WaitingApproval));
    CHECK(v->snapshot().sas == pair->host->hostSession()->snapshot().sas);
    CHECK(!v->snapshot().sas.empty());
    CHECK(pair->frames == 0);  // nothing is streamed before approval
    pair->host->hostSession()->reject();
    CHECK(waitState(v, ViewerState::Ended));
    CHECK(v->snapshot().endReason == "declined");
    CHECK(waitNoHost(*pair->host));

    // accepted in view-only mode
    Animation animation(640, 360);
    auto w = pair->connect(AuthMethod::Ask, "");
    REQUIRE(w != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    Permissions viewOnly{true, false, false, false, false};
    pair->host->hostSession()->approve(viewOnly, false);
    REQUIRE(waitState(w, ViewerState::Active));
    CHECK(w->snapshot().permissions == viewOnly);
    CHECK(!w->canControl());
    CHECK(waitFor([&] { return pair->frames > 20; }, 10000));
    // files are refused without permission
    const fs::path sample = tempRoot() / L"approval" / L"x.txt";
    writeFileAtomic(sample, "x", 1);
    w->transfers()->sendPaths({sample});
    Sleep(500);
    CHECK(w->transfers()->transfers().empty());
    // the owner changes permissions live
    pair->host->hostSession()->setPermissions({true, true, false, true, false});
    CHECK(waitFor([&] { return w->canControl() && w->snapshot().permissions.files; }, 5000));
    // the owner interrupts the session
    pair->host->disconnectIncoming();
    CHECK(waitState(w, ViewerState::Ended));
    CHECK(w->snapshot().endReason == "closed");
    CHECK(waitNoHost(*pair->host));
}

void testSessionCodeAndData() {
    auto pair = Pair::create(L"code");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) {
        s.codeSkipsApproval = true;
        s.defaultPermissions.files = true;  // this test also moves files
    });

    auto wrong = pair->connect(AuthMethod::Code, "ZZZZZZ");
    REQUIRE(wrong != nullptr);
    CHECK(waitState(wrong, ViewerState::Ended));
    CHECK(wrong->snapshot().endReason == "badcode");
    CHECK(waitNoHost(*pair->host));
    CHECK(pair->frames == 0);

    Animation animation(1280, 720);
    auto v = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(v != nullptr);
    REQUIRE(waitState(v, ViewerState::Active));
    REQUIRE(waitHost(*pair->host, HostState::Active));
    auto h = pair->host->hostSession();
    CHECK(h->snapshot().codeVerified);
    CHECK(waitFor([&] { return pair->frames > 60; }, 10000));
    Sleep(2500);
    const auto stats = v->receiver().stats();
    const auto host = h->snapshot().video;
    const auto peer = v->peerStats();
    std::printf("    video %dx%d, %.1f fps, %.0f kbit/s, latency %.1f ms, decode %.2f ms (%s)\n", stats.width,
                stats.height, stats.fps, stats.kbps, stats.latencyMs, stats.decodeMs,
                stats.hardwareDecoder ? "hardware" : "software");
    std::printf("    host: %s, %s, encode %.2f ms, target %d kbit/s; route %s/%s, rtt %d ms\n", host.encoder.c_str(),
                host.capture.c_str(), host.encodeMs, host.targetKbps, peer.localType.c_str(), peer.remoteType.c_str(),
                v->roundTripMs());
    CHECK(stats.fps > 20);
    CHECK(stats.width > 0);
    CHECK(!peer.relayed);
    CHECK(!v->snapshot().monitors.empty());
    CHECK(waitFor([&] { return v->cursor().shapeSerial > 0; }, 3000));

    // decoded picture is not blank
    bool varied = false;
    v->receiver().withFrame([&](ID3D11Texture2D* tex, int w, int hgt) {
        auto staging = video::createTexture(pair->device.device.Get(), w, hgt, DXGI_FORMAT_NV12, 0,
                                            D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
        pair->device.context->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(pair->device.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            int lo = 255, hi = 0;
            for (int y = 0; y < hgt; y += 7)
                for (int x = 0; x < w; x += 7) {
                    const int l = static_cast<const uint8_t*>(map.pData)[y * map.RowPitch + x];
                    lo = std::min(lo, l);
                    hi = std::max(hi, l);
                }
            varied = hi - lo > 60;
            pair->device.context->Unmap(staging.Get(), 0);
        }
    });
    CHECK(varied);

    // the picture converts back to RGB exactly as the session window and screenshots do it
    bool rendered = false;
    v->receiver().withFrame([&](ID3D11Texture2D* tex, int w, int hgt) {
        auto rgb = video::createTexture(pair->device.device.Get(), w, hgt, DXGI_FORMAT_B8G8R8A8_UNORM,
                                        D3D11_BIND_RENDER_TARGET);
        auto staging = video::createTexture(pair->device.device.Get(), w, hgt, DXGI_FORMAT_B8G8R8A8_UNORM, 0,
                                            D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
        try {
            video::Converter converter(pair->device);
            const RECT all{0, 0, w, hgt};
            const float black[4] = {0, 0, 0, 1};
            converter.toRgb(tex, all, rgb.Get(), all, black);
        } catch (const std::exception& e) {
            std::printf("    %s\n", e.what());
            return;
        }
        pair->device.context->CopyResource(staging.Get(), rgb.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(pair->device.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            int lo = 255, hi = 0;
            for (int y = 0; y < hgt; y += 7)
                for (int x = 0; x < w; x += 7) {
                    const int g = static_cast<const uint8_t*>(map.pData)[y * map.RowPitch + x * 4 + 1];
                    lo = std::min(lo, g);
                    hi = std::max(hi, g);
                }
            rendered = hi - lo > 60;
            pair->device.context->Unmap(staging.Get(), 0);
        }
    });
    CHECK(rendered);

    // quality change
    StreamPreferences prefs = v->snapshot().preferences;
    prefs.quality = Quality::DataSaver;
    v->setPreferences(prefs);
    CHECK(waitFor([&] { return v->receiver().stats().height == 720 || v->receiver().stats().height < 721; }, 8000));
    Sleep(1500);
    CHECK(v->receiver().stats().height <= 720);
    CHECK(v->receiver().stats().fps <= 33);

    // chat both ways
    v->sendChat("ciao dall'altra parte");
    CHECK(waitFor([&] { return h->chat().size() == 1 && !h->chat()[0].mine; }, 3000));
    h->sendChat("ricevuto àèìòù");
    CHECK(waitFor([&] { return v->chat().size() == 2 && v->chat()[1].text == "ricevuto àèìòù"; }, 3000));

    // files and folders, both directions
    const fs::path src = tempRoot() / L"code" / L"send" / L"cartella è";
    fs::create_directories(src / L"sub" / L"empty-dir");
    Bytes big(24 * 1024 * 1024);
    for (size_t i = 0; i < big.size(); i += 65536) {
        const Bytes r = crypto::randomBytes(std::min<size_t>(65536, big.size() - i));
        memcpy(big.data() + i, r.data(), r.size());
    }
    writeFileAtomic(src / L"big.bin", big.data(), big.size());
    writeFileAtomic(src / L"sub" / L"note.txt", "ciao", 4);
    writeFileAtomic(src / L"sub" / L"empty.txt", "", 0);
    const uint64_t start = steadyMs();
    v->transfers()->sendPaths({src});
    CHECK(waitFor([&] {
        auto t = v->transfers()->transfers();
        return !t.empty() && (t[0].state == files::TransferState::Completed ||
                              t[0].state == files::TransferState::Failed);
    }, 90000));
    const auto up = v->transfers()->transfers();
    REQUIRE(!up.empty());
    CHECK(up[0].state == files::TransferState::Completed);
    std::printf("    upload 24 MiB: %.1f MiB/s (error '%s')\n",
                24.0 * 1000 / std::max<uint64_t>(1, steadyMs() - start), up[0].error.c_str());
    const fs::path got = pair->host->hostSession()->localFolder() / L"cartella è";
    auto copy = readFile(got / L"big.bin", 64 * 1024 * 1024);
    CHECK(copy && *copy == big);
    CHECK(readFile(got / L"sub" / L"note.txt").value_or(Bytes{}).size() == 4);
    CHECK(fs::exists(got / L"sub" / L"empty.txt"));
    CHECK(fs::is_directory(got / L"sub" / L"empty-dir"));

    // browse the host and download from it
    v->transfers()->browse(pathUtf8(got));
    CHECK(waitFor([&] { return v->transfers()->listing().entries.size() >= 2; }, 5000));
    // network paths are never opened on behalf of the other side
    v->transfers()->browse("\\\\localhost\\c$");
    CHECK(waitFor([&] { return v->transfers()->listing().path == "\\\\localhost\\c$"; }, 5000));
    CHECK(v->transfers()->listing().failed);
    CHECK(v->transfers()->listing().entries.empty());
    v->transfers()->download({pathUtf8(got / L"sub" / L"note.txt")});
    const fs::path pulled = v->localFolder() / L"note.txt";
    CHECK(waitFor([&] { return fs::exists(pulled); }, 10000));
    // a file pushed by the host waits for the viewer's consent
    h->transfers()->sendPaths({got / L"sub" / L"note.txt"});
    uint32_t offered = 0;
    CHECK(waitFor([&] {
        for (const auto& t : v->transfers()->transfers())
            if (!t.outgoing && t.state == files::TransferState::Offered) offered = t.id;
        return offered != 0;
    }, 5000));
    v->transfers()->respond(offered, true);
    CHECK(waitFor([&] { return fs::exists(v->localFolder() / L"note (2).txt"); }, 10000));
    // cancellation leaves no partial file behind
    v->transfers()->sendPaths({src / L"big.bin"});
    Sleep(60);
    uint32_t running = 0;
    for (const auto& t : v->transfers()->transfers())
        if (t.outgoing && t.state != files::TransferState::Completed) running = t.id;
    if (running) {
        v->transfers()->cancel(running);
        Sleep(800);
        int parts = 0;
        for (const auto& e : fs::recursive_directory_iterator(pair->host->config().downloadDirectory()))
            parts += e.path().extension() == L".fdpart";
        CHECK(parts == 0);
    }

    // automatic reconnection after a dropped connection
    const int before = pair->frames;
    pair->host->executor().invoke([&] { h->end("lost", false); });
    CHECK(waitState(v, ViewerState::Reconnecting, 8000));
    CHECK(waitState(v, ViewerState::Active, 25000));
    CHECK(waitFor([&] { return pair->frames > before + 20; }, 10000));
    CHECK(waitHost(*pair->host, HostState::Active));

    // deliberate disconnection by the viewer
    v->disconnect();
    CHECK(waitState(v, ViewerState::Ended));
    CHECK(waitNoHost(*pair->host));
    const auto known = pair->viewer->config().device(pair->host->myId());
    CHECK(known && !known->publicKey.empty() && known->name == "Host di prova");

    // pinned key mismatch is refused
    DeviceEntry fake = *known;
    fake.publicKey = base64Encode(crypto::randomBytes(64));
    pair->viewer->config().upsertDevice(fake);
    auto pinned = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(pinned != nullptr);
    CHECK(waitState(pinned, ViewerState::Ended));
    CHECK(pinned->snapshot().endReason == "keymismatch");
}

void testUnattendedAndLimits() {
    auto pair = Pair::create(L"unattended");
    REQUIRE(pair->online());
    pair->host->setUnattendedPassword("una-password-lunga");
    auto bad = pair->connect(AuthMethod::Password, "sbagliata");
    REQUIRE(bad != nullptr);
    CHECK(waitState(bad, ViewerState::Ended));
    CHECK(bad->snapshot().endReason == "badpassword");
    CHECK(waitNoHost(*pair->host));

    auto good = pair->connect(AuthMethod::Password, "una-password-lunga");
    REQUIRE(good != nullptr);
    CHECK(waitState(good, ViewerState::Active));  // no approval needed
    // a second viewer is refused while one session is running
    good->disconnect();
    CHECK(waitNoHost(*pair->host));

    // disabled unattended access falls back to refusing the password
    pair->host->config().update([](Settings& s) { s.unattendedEnabled = false; });
    auto off = pair->connect(AuthMethod::Password, "una-password-lunga");
    REQUIRE(off != nullptr);
    CHECK(waitState(off, ViewerState::Ended));
    CHECK(off->snapshot().endReason == "nopassword");
    CHECK(waitNoHost(*pair->host));

    // trusted device: authorised once with the checkbox, then accepted automatically
    auto first = pair->connect(AuthMethod::Ask, "");
    REQUIRE(first != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    pair->host->hostSession()->approve({true, true, true, true, true}, true);
    CHECK(waitState(first, ViewerState::Active));
    first->disconnect();
    CHECK(waitNoHost(*pair->host));
    auto again = pair->connect(AuthMethod::Ask, "");
    REQUIRE(again != nullptr);
    CHECK(waitState(again, ViewerState::Active));
    again->disconnect();
    CHECK(waitNoHost(*pair->host));
    // revocation
    const auto trusted = pair->host->config().trusted();
    REQUIRE(trusted.size() == 1);
    pair->host->config().revoke(trusted[0].publicKey);
    auto revoked = pair->connect(AuthMethod::Ask, "");
    REQUIRE(revoked != nullptr);
    CHECK(waitState(revoked, ViewerState::WaitingApproval));
    revoked->disconnect();  // cancelling removes the pending request
    CHECK(waitNoHost(*pair->host));

    // brute force protection locks password logins and rotates the code
    const std::string code = pair->host->temporaryCode();
    std::string last;
    for (int i = 0; i < 6; ++i) {
        auto attempt = pair->connect(AuthMethod::Code, "AAAAAA");
        if (!attempt) break;
        waitState(attempt, ViewerState::Ended);
        last = attempt->snapshot().endReason;
        waitNoHost(*pair->host);
    }
    CHECK(last == "locked");
    CHECK(pair->host->temporaryCode() != code);

    pair->host->config().update([](Settings& s) { s.allowIncoming = false; });
    auto disabled = pair->connect(AuthMethod::Ask, "");
    REQUIRE(disabled != nullptr);
    CHECK(waitState(disabled, ViewerState::Ended));
    CHECK(disabled->snapshot().endReason == "disabled");
}

// Minimal TURN client (RFC 5766) that proves the embedded server really forwards data.
struct Stun {
    Bytes msg;
    Stun(uint16_t type, const Bytes& transaction) {
        msg = {uint8_t(type >> 8), uint8_t(type), 0, 0, 0x21, 0x12, 0xA4, 0x42};
        msg.insert(msg.end(), transaction.begin(), transaction.end());
    }
    void attribute(uint16_t type, const void* data, size_t size) {
        auto p = static_cast<const uint8_t*>(data);
        msg.insert(msg.end(), {uint8_t(type >> 8), uint8_t(type), uint8_t(size >> 8), uint8_t(size)});
        msg.insert(msg.end(), p, p + size);
        while (msg.size() % 4) msg.push_back(0);
        setLength(msg.size() - 20);
    }
    void setLength(size_t n) {
        msg[2] = uint8_t(n >> 8);
        msg[3] = uint8_t(n);
    }
    void xorAddress(uint16_t type, const sockaddr_in& a) {
        const uint32_t ip = ntohl(a.sin_addr.s_addr) ^ 0x2112A442u;
        const uint16_t port = ntohs(a.sin_port) ^ 0x2112;
        const uint8_t v[8] = {0, 1, uint8_t(port >> 8), uint8_t(port), uint8_t(ip >> 24), uint8_t(ip >> 16),
                              uint8_t(ip >> 8), uint8_t(ip)};
        attribute(type, v, 8);
    }
    void integrity(const Bytes& key) {  // MESSAGE-INTEGRITY, HMAC-SHA1
        setLength(msg.size() - 20 + 24);
        uint8_t mac[20];
        BCRYPT_ALG_HANDLE alg;
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
        BCryptHash(alg, const_cast<PUCHAR>(key.data()), ULONG(key.size()), msg.data(), ULONG(msg.size()), mac, 20);
        BCryptCloseAlgorithmProvider(alg, 0);
        attribute(0x0008, mac, 20);
    }
};

std::map<uint16_t, Bytes> stunAttributes(const Bytes& m) {
    std::map<uint16_t, Bytes> out;
    for (size_t i = 20; i + 4 <= m.size();) {
        const uint16_t type = uint16_t(m[i] << 8 | m[i + 1]);
        const size_t n = size_t(m[i + 2] << 8 | m[i + 3]);
        if (i + 4 + n > m.size()) break;
        out[type] = Bytes(m.begin() + i + 4, m.begin() + i + 4 + n);
        i += 4 + ((n + 3) & ~size_t(3));
    }
    return out;
}

sockaddr_in unxor(const Bytes& v) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    if (v.size() >= 8) {
        a.sin_port = htons(uint16_t((v[2] << 8 | v[3]) ^ 0x2112));
        a.sin_addr.s_addr = htonl((uint32_t(v[4]) << 24 | v[5] << 16 | v[6] << 8 | v[7]) ^ 0x2112A442u);
    }
    return a;
}

void testRelay() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    // a rendezvous client obtains the relay credentials exactly as the application does
    auto pair = Pair::create(L"relay");
    REQUIRE(pair->online());
    net::RelayInfo relay;
    pair->viewer->executor().invoke([&] { relay = pair->viewer->peerOptions().serverRelay; });
    REQUIRE(relay.port != 0 && !relay.user.empty());

    auto udp = [](std::optional<in_addr> at = {}) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        if (at) a.sin_addr = *at;
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        DWORD timeout = 2000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        return s;
    };
    auto sendTo = [](SOCKET s, const Bytes& b, const sockaddr_in& a) {
        sendto(s, reinterpret_cast<const char*>(b.data()), int(b.size()), 0, reinterpret_cast<const sockaddr*>(&a),
               sizeof a);
    };
    auto receive = [](SOCKET s, sockaddr_in* from = nullptr) {
        Bytes b(2048);
        sockaddr_in a{};
        int len = sizeof a;
        const int n = recvfrom(s, reinterpret_cast<char*>(b.data()), int(b.size()), 0, reinterpret_cast<sockaddr*>(&a),
                               &len);
        if (from) *from = a;
        b.resize(n > 0 ? n : 0);
        return b;
    };
    // a non-loopback address of this computer: the relay never sends back into loopback
    sockaddr_in own{};
    {
        char host[256] = "";
        gethostname(host, sizeof host);
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(host, nullptr, &hints, &found) == 0) {
            for (addrinfo* a = found; a; a = a->ai_next) {
                const auto candidate = *reinterpret_cast<sockaddr_in*>(a->ai_addr);
                const uint32_t ip = ntohl(candidate.sin_addr.s_addr);
                if ((ip >> 24) != 127 && (ip >> 16) != 0xA9FE) {
                    own = candidate;
                    break;
                }
            }
            freeaddrinfo(found);
        }
    }
    REQUIRE(own.sin_family == AF_INET);
    SOCKET client = udp(), other = udp(own.sin_addr);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(relay.port);
    inet_pton(AF_INET, "127.0.0.1", &server.sin_addr);
    const uint8_t transportUdp[4] = {17, 0, 0, 0};

    Stun first(0x0003, crypto::randomBytes(12));
    first.attribute(0x0019, transportUdp, 4);
    sendTo(client, first.msg, server);
    auto challenge = stunAttributes(receive(client));
    REQUIRE(challenge.count(0x0014) && challenge.count(0x0015));  // realm and nonce
    const Bytes realm = challenge[0x0014], nonce = challenge[0x0015];
    const std::string material = relay.user + ":" + std::string(realm.begin(), realm.end()) + ":" + relay.password;
    Bytes key(16);
    {
        BCRYPT_ALG_HANDLE alg;
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0);
        BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(material.data())),
                   ULONG(material.size()), key.data(), 16);
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    auto authenticated = [&](uint16_t type, const std::function<void(Stun&)>& fill, const Bytes& k) {
        Stun m(type, crypto::randomBytes(12));
        fill(m);
        m.attribute(0x0006, relay.user.data(), relay.user.size());
        m.attribute(0x0014, realm.data(), realm.size());
        m.attribute(0x0015, nonce.data(), nonce.size());
        m.integrity(k);
        sendTo(client, m.msg, server);
        return receive(client);
    };
    // wrong credentials are refused
    const Bytes refused = authenticated(0x0003, [&](Stun& m) { m.attribute(0x0019, transportUdp, 4); }, Bytes(16, 1));
    CHECK(refused.size() >= 20 && !(refused[0] == 0x01 && refused[1] == 0x03));

    const Bytes allocated = authenticated(0x0003, [&](Stun& m) { m.attribute(0x0019, transportUdp, 4); }, key);
    REQUIRE(allocated.size() >= 20 && allocated[0] == 0x01 && allocated[1] == 0x03);
    sockaddr_in relayed = unxor(stunAttributes(allocated)[0x0016]);
    relayed.sin_addr = own.sin_addr;

    // nowhere inside this computer or its network that no FeliDesk computer uses
    {
        auto refusedFor = [&](const char* ip, uint16_t port, uint8_t type) {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_port = htons(port);
            if (ip)
                inet_pton(AF_INET, ip, &to.sin_addr);
            else
                to.sin_addr = own.sin_addr;
            const Bytes answer = authenticated(type, [&](Stun& m) {
                if (type == 0x09) {
                    static uint8_t number = 0;  // a new channel each time
                    const uint8_t channel[4] = {0x40, ++number, 0, 0};
                    m.attribute(0x000C, channel, 4);
                }
                m.xorAddress(0x0012, to);
            }, key);
            return answer.size() >= 20 && answer[0] == 0x01 && answer[1] == (0x10 | type);
        };
        CHECK(refusedFor("127.0.0.1", 50000, 0x08));
        CHECK(refusedFor("127.0.0.1", 50000, 0x09));
        CHECK(refusedFor(nullptr, 53, 0x08));
        CHECK(refusedFor(nullptr, 5353, 0x08));
        CHECK(refusedFor("10.255.255.1", 50000, 0x08));
        CHECK(refusedFor("192.168.255.254", 50000, 0x09));
        CHECK(refusedFor("169.254.1.1", 50000, 0x08));
        CHECK(refusedFor("239.255.255.250", 50000, 0x08));
        CHECK(refusedFor("255.255.255.255", 50000, 0x08));
        CHECK(refusedFor("0.0.0.0", 50000, 0x08));
        CHECK(refusedFor("203.0.113.5", 53, 0x08));
        CHECK(!refusedFor("203.0.113.5", 50000, 0x08));  // an address on the Internet is fine
    }

    sockaddr_in otherAddress{};
    int len = sizeof otherAddress;
    getsockname(other, reinterpret_cast<sockaddr*>(&otherAddress), &len);
    const Bytes permitted = authenticated(0x0008, [&](Stun& m) { m.xorAddress(0x0012, otherAddress); }, key);
    REQUIRE(permitted.size() >= 20 && permitted[0] == 0x01 && permitted[1] == 0x08);

    // peer -> relay -> client
    sendTo(other, Bytes{'p', 'i', 'n', 'g'}, relayed);
    auto data = stunAttributes(receive(client));
    CHECK(data[0x0013] == (Bytes{'p', 'i', 'n', 'g'}));
    // client -> relay -> peer
    Stun indication(0x0016, crypto::randomBytes(12));
    indication.xorAddress(0x0012, otherAddress);
    indication.attribute(0x0013, "pong", 4);
    sendTo(client, indication.msg, server);
    sockaddr_in from{};
    CHECK(receive(other, &from) == (Bytes{'p', 'o', 'n', 'g'}));
    CHECK(from.sin_port == relayed.sin_port);
    std::printf("    TURN allocation, permission and relaying in both directions verified (UDP %u)\n", relay.port);
    closesocket(client);
    closesocket(other);
    WSACleanup();
}

void testInputLive() {
    if (!gInput) {
        std::printf("    skipped (run with --input; it briefly moves the mouse and types into its own window)\n");
        return;
    }
    // the events travel through a real session: viewer -> encrypted channel -> host -> SendInput
    auto pair = Pair::create(L"input");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    REQUIRE(waitFor([&] { return session->canControl() && !session->snapshot().monitors.empty(); }, 5000));
    static std::wstring typed;
    static int clicks;
    typed.clear();
    clicks = 0;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
        if (m == WM_CHAR) typed += static_cast<wchar_t>(w);
        if (m == WM_LBUTTONDOWN) ++clicks;
        return DefWindowProcW(h, m, w, l);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FeliDeskInputTest";
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"FeliDesk input test", WS_POPUP | WS_VISIBLE, 200, 200,
                             400, 300, nullptr, nullptr, wc.hInstance, nullptr);
    auto pump = [](unsigned ms) {
        const uint64_t end = steadyMs() + ms;
        do {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(5);
        } while (steadyMs() < end);
    };
    SetForegroundWindow(w);
    SetFocus(w);
    pump(300);
    POINT saved;
    GetCursorPos(&saved);
    const auto monitors = video::enumerateMonitors();
    REQUIRE(!monitors.empty());
    const RECT r = monitors[0].rect;
    auto send = [&](const InputEvent& event) { session->sendInput(event); };
    auto normal = [&](int px, int py, InputEvent& e) {
        e.x = static_cast<uint16_t>((px - r.left) * 65535.0 / (r.right - r.left - 1) + 0.5);
        e.y = static_cast<uint16_t>((py - r.top) * 65535.0 / (r.bottom - r.top - 1) + 0.5);
    };
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::MouseMove);
    normal(397, 351, e);
    send(e);
    pump(150);
    POINT now;
    GetCursorPos(&now);
    std::printf("    pointer target 397,351 -> %ld,%ld\n", now.x, now.y);
    CHECK(abs(now.x - 397) <= 1 && abs(now.y - 351) <= 1);
    e.type = static_cast<uint8_t>(InputType::MouseButton);
    e.flags = kInputDown | kInputHasPosition;
    send(e);
    e.flags = kInputHasPosition;
    send(e);
    pump(400);
    {
        wchar_t under[128] = L"", front[128] = L"";
        GetClassNameW(WindowFromPoint(now), under, 128);
        GetClassNameW(GetForegroundWindow(), front, 128);
        std::printf("    clicks %d, window under pointer '%ls', foreground '%ls'\n", clicks, under, front);
    }
    if (GetForegroundWindow() == w) {
        CHECK(clicks == 1);
        for (UINT vk : {0x46u, 0x45u, 0x4Cu, 0x49u}) {  // F E L I
            InputEvent k{};
            k.type = static_cast<uint8_t>(InputType::Key);
            k.scan = static_cast<uint16_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
            k.vk = static_cast<uint16_t>(vk);
            k.flags = kInputDown;
            send(k);
            k.flags = 0;
            send(k);
        }
        pump(300);
        CHECK(typed == L"feli" || typed == L"FELI");
        // characters of other layouts arrive as written, whatever layout is in use here
        typed.clear();
        const std::wstring foreign = L"жßñΩ€@\U0001F600";
        for (wchar_t unit : foreign) {
            InputEvent t{};
            t.type = static_cast<uint8_t>(InputType::Text);
            t.flags = kInputDown;
            t.data = static_cast<int16_t>(unit);
            send(t);
        }
        pump(500);
        std::printf("    %zu of %zu characters of other layouts typed correctly\n",
                    typed == foreign ? foreign.size() : 0, foreign.size());
        CHECK(typed == foreign);
    } else {
        std::printf("    keyboard check skipped: the test window could not take the focus\n");
    }
    // once the owner revokes control, further input is ignored
    pair->host->hostSession()->setPermissions({true, false, false, false, false});
    pump(500);
    e = {};
    e.type = static_cast<uint8_t>(InputType::MouseMove);
    normal(500, 420, e);
    POINT before, after;
    GetCursorPos(&before);
    send(e);
    pump(300);
    GetCursorPos(&after);
    CHECK(abs(after.x - 500) > 3 || abs(after.y - 420) > 3 || (before.x == after.x && before.y == after.y));
    SetCursorPos(saved.x, saved.y);
    DestroyWindow(w);
    session->disconnect();
}

// ---------------------------------------------------------------- remote operator limits

// The window background: no flat steps and no jumps, checked on the pixels themselves.
void testBackdrop() {
    const int w = 1920, h = 1080;
    const uint64_t start = steadyUs();
    const auto pixels = ui::paintBackdrop(w, h);
    const double ms = (steadyUs() - start) / 1000.0;
    REQUIRE(pixels.size() == static_cast<size_t>(w) * h * 4);
    CHECK(pixels == ui::paintBackdrop(w, h));  // the same grain every time: no flicker
    int longest = 0, jump = 0;
    for (int y = 0; y < h; y += 7) {
        int run = 1;
        for (int x = 1; x < w; ++x) {
            const uint8_t* a = &pixels[(static_cast<size_t>(y) * w + x - 1) * 4];
            const uint8_t* b = a + 4;
            run = std::memcmp(a, b, 3) == 0 ? run + 1 : 1;
            longest = std::max(longest, run);
            for (int c = 0; c < 3; ++c) jump = std::max(jump, std::abs(int(a[c]) - int(b[c])));
        }
    }
    // averages over 16 x 16 blocks show the underlying colour without the grain
    auto mean = [&](int bx, int by, int channel) {
        int sum = 0;
        for (int y = by; y < by + 16; ++y)
            for (int x = bx; x < bx + 16; ++x) sum += pixels[(static_cast<size_t>(y) * w + x) * 4 + channel];
        return sum / 256.0;
    };
    double step = 0;
    for (int by = 0; by + 16 <= h; by += 16)
        for (int bx = 16; bx + 16 <= w; bx += 16)
            for (int c = 0; c < 3; ++c) step = std::max(step, std::abs(mean(bx, by, c) - mean(bx - 16, by, c)));
    std::printf("    %d x %d in %.1f ms: longest flat run %d px, largest pixel step %d, largest block step %.2f\n", w,
                h, ms, longest, jump, step);
    CHECK(longest < 40);
    CHECK(jump <= 3);
    CHECK(step < 2.5);
    CHECK(pixels[3] == 255);
    Bitmap preview;
    preview.width = w;
    preview.height = h;
    preview.bgra = pixels;
    const Bytes png = encodePng(preview);
    CHECK(writeFileAtomic(tempRoot() / L"backdrop.png", png.data(), png.size()));
    std::printf("    preview: %s\n", pathUtf8(tempRoot() / L"backdrop.png").c_str());
}

void testRemotePolicy() {
    CHECK(normalizedFps(0) == 30 && normalizedFps(60) == 60 && normalizedFps(75) == 120 &&
          normalizedFps(1000) == 144);
    for (const char* id : {"win.min", "win.close", "nav0", "nav2#0", "settings.menu1", "settings.menu3",
                           "video.fps#2", "video.audio", "chat.input", "chat.send", "ind.stop", "ind.perms",
                           "files.send", "files.tab#1", "transfer.7.x", "transfer.7.open", "dev.123.star",
                           "home.dev.123.star", "general.language#1", "home.copyid"})
        CHECK(ui::remoteMayUse(id));
    for (const char* id :
         {"settings.menu2", "home.status", "home.invite", "home.newcode", "home.connect", "home.remote",
          "home.secret", "home.dev.123", "home.dev.123.go", "dev.123.go", "dev.123.delete", "dev.123.confirm",
          "trust.AAAA", "sec.incoming", "sec.skip", "sec.lock", "sec.unattended", "sec.pw1", "sec.pw.set",
          "sec.default.control", "sec.unattended.p.files", "net.invite", "net.apply", "net.copy0", "net.newkey",
          "net.mode#1", "setup.host", "setup.use", "general.autostart", "general.tray", "general.folder",
          "general.name", "about.logs", "req.accept", "req.reject", "req.control", "req.trust", "ind.p.control",
          "ind.p.files", "ind.collapse", "ind.expand", "transfer.7.accept", "transfer.7.reject", "bar.disconnect", "popup.key0", "end.retry",
          "update.signin", "update.install", "update.banner", "update.signout", "update.popup", "offer.update",
          "offer.never", "popup.keyboard",
          "browse.download", "browse.upload", "attach.pick", "attach.3.accept",
          "attach.3.open", "sec.share.choose", "sec.default.shared", "req.shared", "ind.p.shared", "ind.p.view",
          "ind.preset#0", "ind.preset#3", "something.new"})
        CHECK(!ui::remoteMayUse(id));

    // the island's ready-made permissions: none of them opens the whole file system
    using ui::PermissionPreset;
    for (auto preset : {PermissionPreset::Full, PermissionPreset::View, PermissionPreset::Control}) {
        const Permissions p = ui::presetPermissions(preset);
        CHECK(!p.files && p.view && ui::presetOf(p) == preset);
    }
    const Permissions full = ui::presetPermissions(PermissionPreset::Full);
    CHECK(full.control && full.audio && full.clipboard && full.shared);
    Permissions own = full;
    own.files = true;
    CHECK(ui::presetOf(own) == PermissionPreset::Custom);
}

// A window with one control the remote operator may use and one reserved to the owner.
class PolicyWindow : public ui::Window {
public:
    int allowed = 0, reserved = 0;
    std::wstring text;

protected:
    void draw(ui::Ui& u) override {
        if (u.button("video.test", {20, 20, 160, 40}, L"A", ui::ButtonKind::Primary)) ++allowed;
        if (u.button("sec.test", {20, 80, 160, 40}, L"R", ui::ButtonKind::Primary)) ++reserved;
        u.textInput("sec.field", {20, 140, 160, 40}, text, {});
    }
};

void testRemoteWindow() {
    if (!gInput) {
        std::printf("    skipped (run with --input; it moves the mouse and clicks its own window)\n");
        return;
    }
    ui::GfxCore::get();
    PolicyWindow window;
    ui::WindowOptions options;
    options.title = L"FeliDesk policy test";
    options.width = 260;
    options.height = 220;
    options.topmost = true;
    REQUIRE(window.create(options));
    window.show();
    auto pump = [](unsigned ms) {
        const uint64_t end = steadyMs() + ms;
        do {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(5);
        } while (steadyMs() < end);
    };
    pump(500);
    POINT saved;
    GetCursorPos(&saved);
    const float scale = GetDpiForWindow(window.hwnd()) / 96.0f;
    auto screen = [&](int x, int y) {
        POINT p{static_cast<LONG>(x * scale), static_cast<LONG>(y * scale)};
        ClientToScreen(window.hwnd(), &p);
        return p;
    };
    // a real SendInput click, tagged like FeliDesk's remote input or not
    auto click = [&](int x, int y, ULONG_PTR tag) {
        const POINT p = screen(x, y);
        SetCursorPos(p.x, p.y);
        pump(80);
        INPUT in[2]{};
        for (int i = 0; i < 2; ++i) {
            in[i].type = INPUT_MOUSE;
            in[i].mi.dwFlags = i ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
            in[i].mi.dwExtraInfo = tag;
        }
        SendInput(2, in, sizeof(INPUT));
        pump(150);
    };
    // without a remote session: other programs' input behaves as before, FeliDesk's is limited
    click(100, 40, input::kInjectedTag);
    click(100, 100, input::kInjectedTag);
    const bool reachable = window.allowed == 1;
    if (!reachable) {
        std::printf("    skipped: the test window could not receive the clicks\n");
    } else {
        CHECK(window.reserved == 0);
        click(100, 100, 0);
        CHECK(window.reserved == 1);
        {
            input::RemoteControlScope remote;
            pump(100);
            click(100, 40, input::kInjectedTag);
            CHECK(window.allowed == 2);
            click(100, 100, input::kInjectedTag);
            click(100, 100, 0);  // injected by any other program during the session
            // messages posted straight to the window, bypassing the input system
            const LPARAM at = MAKELPARAM(static_cast<int>(100 * scale), static_cast<int>(100 * scale));
            PostMessageW(window.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, at);
            PostMessageW(window.hwnd(), WM_LBUTTONUP, 0, at);
            pump(200);
            CHECK(window.reserved == 1);
            // typing into a reserved field
            click(100, 160, input::kInjectedTag);
            INPUT key[2]{};
            for (int i = 0; i < 2; ++i) {
                key[i].type = INPUT_KEYBOARD;
                key[i].ki.wVk = 'F';
                key[i].ki.dwFlags = i ? KEYEVENTF_KEYUP : 0;
                key[i].ki.dwExtraInfo = input::kInjectedTag;
            }
            if (GetForegroundWindow() == window.hwnd()) {
                SendInput(2, key, sizeof(INPUT));
                pump(250);
                CHECK(window.text.empty());
                CHECK(input::latestActionInjected());
            }
        }
        CHECK(!input::latestActionInjected());
        click(100, 100, 0);
        CHECK(window.reserved == 2);
    }
    SetCursorPos(saved.x, saved.y);
    window.destroy();
}

void testRemoteControlSession() {
    auto pair = Pair::create(L"control");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });
    CHECK(!input::remoteControlActive());
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    CHECK(waitFor([] { return input::remoteControlActive(); }, 5000));
    // revoking control ends the restrictions, disconnecting as well
    pair->host->hostSession()->setPermissions({true, false, false, false, false});
    CHECK(waitFor([] { return !input::remoteControlActive(); }, 5000));
    pair->host->hostSession()->setPermissions({true, true, false, false, false});
    CHECK(waitFor([] { return input::remoteControlActive(); }, 5000));
    session->disconnect();
    CHECK(waitNoHost(*pair->host));
    CHECK(waitFor([] { return !input::remoteControlActive(); }, 5000));
}

// ---------------------------------------------------------------- shared folder and chat files

void testSharedFolderAndChat() {
    auto pair = Pair::create(L"share");
    REQUIRE(pair->online());
    const fs::path root = tempRoot() / L"share" / L"world";
    const fs::path shared = root / L"shared", outside = root / L"outside";
    fs::create_directories(shared / L"sub");
    fs::create_directories(outside);
    auto write = [](const fs::path& p, const std::string& text) { return writeFileAtomic(p, text.data(), text.size()); };
    auto text = [](const fs::path& p) {
        const auto raw = readFile(p);
        return raw ? std::string(raw->begin(), raw->end()) : std::string("<missing>");
    };
    write(shared / L"a.txt", "alpha");
    write(shared / L"sub" / L"b.txt", "beta");
    write(outside / L"secret.txt", "secret");
    // a junction inside the shared folder that points out of it
    std::wstring command = L"cmd.exe /d /c mklink /J \"" + (shared / L"door").native() + L"\" \"" +
                           outside.native() + L"\" >nul";
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION process{};
    REQUIRE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startup, &process));
    WaitForSingleObject(process.hProcess, 10000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    REQUIRE(fs::exists(shared / L"door" / L"secret.txt"));

    // what may be shared at all
    const fs::path data = pair->host->config().directory();
    CHECK(files::shareableFolder(shared, data));
    for (const fs::path& refused : {fs::path(L"C:\\"), knownFolder(FOLDERID_Windows),
                                    knownFolder(FOLDERID_RoamingAppData), knownFolder(FOLDERID_Profile), data,
                                    data.parent_path(), fs::path(L"\\\\server\\share"), shared / L"a.txt",
                                    fs::path()})
        CHECK(!files::shareableFolder(refused, data));
    CHECK(files::resolveShared(shared, "share:sub/b.txt").has_value());
    for (const char* escape : {"share:..", "share:../outside/secret.txt", "share:door", "share:door/secret.txt",
                               "share:C:/Windows", "share:sub/../../outside", "sub/b.txt"})
        CHECK(!files::resolveShared(shared, escape).has_value());

    pair->host->config().update([&](Settings& s) {
        s.codeSkipsApproval = true;
        s.sharedFolder = pathUtf8(shared);
        s.defaultPermissions = {true, false, false, false, false, true};
    });
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    CHECK(session->snapshot().permissions.shared && !session->snapshot().permissions.files);
    // the controlled computer reports its keyboard layout
    if (input::foregroundLayout()) CHECK(waitFor([&] { return session->hostLayout() != 0; }, 3000));
    REQUIRE(waitFor([&] { return session->transfers() != nullptr; }, 3000));
    auto manager = session->transfers();
    // each side has one folder for this session; the host's lies inside the shared folder
    const fs::path got = tempRoot() / L"share" / L"viewer-downloads" / utf8Path(session->folderName());
    const fs::path hostGot = tempRoot() / L"share" / L"host-downloads" /
                             utf8Path(pair->host->hostSession()->folderName());
    const fs::path own = pair->host->hostSession()->localFolder();
    CHECK(own.parent_path() == shared && fs::is_directory(own));
    CHECK(session->localFolder() == got && fs::is_directory(got));
    // nothing else in the shared folder is visible, only what is in the session folder
    CHECK(manager != nullptr);
    fs::create_directories(own / L"sub");
    write(own / L"a.txt", "alpha");
    write(own / L"sub" / L"b.txt", "beta");
    {
        std::wstring door = L"cmd.exe /d /c mklink /J \"" + (own / L"door").native() + L"\" \"" +
                            outside.native() + L"\" >nul";
        PROCESS_INFORMATION child{};
        REQUIRE(CreateProcessW(nullptr, door.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                               &startup, &child));
        WaitForSingleObject(child.hProcess, 10000);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }

    auto open = [&](const std::string& path) {
        manager->browse(path);
        Sleep(60);
        const bool answered = waitFor([&] {
            const auto l = manager->listing();
            return l.failed || !l.entries.empty() || l.path == path;
        }, 3000);
        Sleep(200);
        return answered ? manager->listing() : files::RemoteListing{};
    };
    auto names = [](const files::RemoteListing& l) {
        std::set<std::string> out;
        for (const auto& e : l.entries) out.insert(e.name + "|" + e.path);
        return out;
    };
    auto top = open("");
    CHECK(top.top && top.path == "share:" && !top.failed);
    CHECK((names(top) == std::set<std::string>{"a.txt|share:a.txt", "sub|share:sub"}));  // no junction
    auto inner = open("share:sub");
    CHECK(inner.parent == "share:" && (names(inner) == std::set<std::string>{"b.txt|share:sub/b.txt"}));
    for (const std::string& escape : {std::string("share:.."), std::string("share:door"), pathUtf8(outside),
                                      std::string("C:\\"), std::string("share:../outside")}) {
        const auto l = open(escape);
        CHECK(l.failed && l.entries.empty());
    }

    manager->download({"share:a.txt", "share:sub"});
    CHECK(waitFor([&] { return text(got / L"a.txt") == "alpha" && text(got / L"sub" / L"b.txt") == "beta"; }, 8000));
    manager->download({pathUtf8(outside / L"secret.txt"), "share:door/secret.txt", "share:../outside/secret.txt",
                       "share:door"});
    Sleep(1500);
    CHECK(!fs::exists(got / L"secret.txt") && !fs::exists(got / L"door"));

    const fs::path mine = root / L"upload.txt";
    write(mine, "from the viewer");
    manager->sendPaths({mine});
    CHECK(waitFor([&] { return text(own / L"upload.txt") == "from the viewer"; }, 8000));
    manager->sendPaths({mine}, false, "share:sub");
    CHECK(waitFor([&] { return text(own / L"sub" / L"upload.txt") == "from the viewer"; }, 8000));
    CHECK(!fs::exists(shared / L"upload.txt"));
    for (const char* escape : {"share:door", "share:..", "share:../outside", "share:nowhere"})
        manager->sendPaths({mine}, false, escape);
    Sleep(1500);
    CHECK(!fs::exists(outside / L"upload.txt") && !fs::exists(root / L"outside (2)"));
    CHECK(!fs::exists(hostGot / L"upload.txt"));

    // chat attachments need no permission on files, and land in the Chat folder only
    Bitmap picture;
    picture.width = picture.height = 24;
    picture.bgra.assign(24 * 24 * 4, 200);
    const Bytes png = encodePng(picture);
    const fs::path photo = root / L"photo.png";
    writeFileAtomic(photo, png.data(), png.size());
    pair->host->hostSession()->setPermissions({true, false, false, false, false, false});
    CHECK(waitFor([&] { return !session->snapshot().permissions.shared; }, 5000));
    CHECK(open("").failed);
    manager->sendPaths({mine});
    CHECK(session->sendChatFile(photo));
    auto hostSession = pair->host->hostSession();
    CHECK(waitFor([&] { return fs::exists(hostGot / L"Chat" / L"photo.png"); }, 8000));  // no shared folder now
    CHECK(readFile(hostGot / L"Chat" / L"photo.png") == png);
    CHECK(waitFor([&] { return hostSession->chat().size() == 1 && hostSession->unreadChat() == 1; }, 3000));
    CHECK(session->chat().size() == 1 && session->chat()[0].file != 0);
    CHECK(session->sendChatFile(mine));  // not a picture: waits for the owner
    CHECK(waitFor([&] { return hostSession->chat().size() == 2; }, 5000));
    Sleep(800);
    CHECK(!fs::exists(hostGot / L"Chat" / L"upload.txt"));
    if (hostSession->chat().size() == 2) {
        const auto offered = hostSession->chat()[1];
        CHECK(offered.text == "upload.txt" && !offered.mine);
        hostSession->transfers()->respond(offered.file, true);
        CHECK(waitFor([&] { return text(hostGot / L"Chat" / L"upload.txt") == "from the viewer"; }, 8000));
    }
    CHECK(hostSession->sendChatFile(photo));
    CHECK(waitFor([&] { return fs::exists(got / L"Chat" / L"photo.png"); }, 8000));
    CHECK(!session->sendChatFile(shared));  // folders are not attachments
    CHECK(!fs::exists(shared / L"photo.png"));

    // with access to everything, the shared folder is one more place to go
    pair->host->hostSession()->setPermissions({true, false, false, true, false, true});
    CHECK(waitFor([&] { return session->snapshot().permissions.files; }, 5000));
    top = open("");
    CHECK(!top.entries.empty() && top.entries[0].path == "share:");
    CHECK(!open("share:").top);
    CHECK(!open(pathUtf8(outside)).failed);
    manager->download({pathUtf8(outside / L"secret.txt")});
    CHECK(waitFor([&] { return text(got / L"secret.txt") == "secret"; }, 8000));
    fs::remove(own / L"upload.txt");
    manager->sendPaths({mine});  // with the shared folder granted, uploads go to the session folder
    CHECK(waitFor([&] { return text(own / L"upload.txt") == "from the viewer"; }, 8000));
    pair->host->hostSession()->setPermissions({true, false, false, true, false, false});
    CHECK(waitFor([&] { return !session->snapshot().permissions.shared; }, 5000));
    manager->sendPaths({mine});
    CHECK(waitFor([&] { return text(hostGot / L"upload.txt") == "from the viewer"; }, 8000));
    session->disconnect();
    CHECK(waitNoHost(*pair->host));
    // remove the junctions themselves, never what they point to
    RemoveDirectoryW((own / L"door").c_str());
    RemoveDirectoryW((shared / L"door").c_str());
    CHECK(fs::exists(outside / L"secret.txt"));
}

// The chat with attachments, drawn by the real panel in windows placed outside every
// monitor and saved as pictures, to check the layout without putting anything on screen.
class ChatWindow : public ui::Window {
public:
    std::shared_ptr<SessionBase> session;
    ui::ChatPanel panel;

protected:
    void draw(ui::Ui& u) override {
        panel.draw(u, ui::Rect{0, 0, clientRect().w, clientRect().h}.inset(14), session, hwnd_);
    }
};

class FilesWindow : public ui::Window {
public:
    std::shared_ptr<SessionBase> session;
    bool hostSide = false;  // the panel of the controlled computer, shared folder only
    ui::FilesPanel viewerPanel{true}, hostPanel{false};

protected:
    void draw(ui::Ui& u) override {
        const ui::Rect area = ui::Rect{0, 0, clientRect().w, clientRect().h}.inset(14);
        if (hostSide)
            hostPanel.draw(u, area, session, false, false, true, hwnd_);
        else
            viewerPanel.draw(u, area, session, true, true, true, hwnd_);
    }
};

bool saveWindow(HWND window, const fs::path& file) {
    RECT r{};
    GetClientRect(window, &r);
    const int w = r.right, h = r.bottom;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, dib);
    const bool ok = PrintWindow(window, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */) != 0;
    GdiFlush();
    Bitmap image;
    image.width = w;
    image.height = h;
    image.bgra.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + static_cast<size_t>(w) * h * 4);
    for (size_t i = 3; i < image.bgra.size(); i += 4) image.bgra[i] = 255;
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    const Bytes png = encodePng(image);
    return ok && writeFileAtomic(file, png.data(), png.size());
}

void testChatView() {
    if (!gViews) {
        std::printf("    skipped (run with --views)\n");
        return;
    }
    auto pair = Pair::create(L"view");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    REQUIRE(waitFor([&] { return session->transfers() != nullptr; }, 3000));
    auto host = pair->host->hostSession();
    Bitmap picture;
    picture.width = 640;
    picture.height = 360;
    picture.bgra.resize(640 * 360 * 4);
    for (int y = 0; y < 360; ++y)
        for (int x = 0; x < 640; ++x) {
            uint8_t* p = &picture.bgra[(static_cast<size_t>(y) * 640 + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / 640);
            p[1] = static_cast<uint8_t>(y * 255 / 360);
            p[2] = ((x / 80 + y / 60) % 2) ? 230 : 60;
            p[3] = 255;
        }
    const Bytes png = encodePng(picture);
    const fs::path photo = tempRoot() / L"view" / L"schermata di prova.png";
    const fs::path document = tempRoot() / L"view" / L"appunti della riunione.pdf";
    writeFileAtomic(photo, png.data(), png.size());
    writeFileAtomic(document, "pdf", 3);
    session->sendChat("Ciao, ti mando una schermata");
    CHECK(session->sendChatFile(photo));
    Sleep(600);
    CHECK(session->sendChatFile(document));
    CHECK(waitFor([&] { return host->chat().size() == 3; }, 6000));
    Sleep(800);
    ui::GfxCore::get();
    auto shot = [&](std::shared_ptr<SessionBase> who, const wchar_t* name) {
        ChatWindow window;
        window.session = std::move(who);
        ui::WindowOptions o;
        o.width = 360;
        o.height = 620;
        o.toolWindow = true;
        o.noActivate = true;
        REQUIRE(window.create(o));
        SetWindowPos(window.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        window.show(false);
        const uint64_t end = steadyMs() + 900;
        while (steadyMs() < end) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            Sleep(10);
        }
        CHECK(saveWindow(window.hwnd(), tempRoot() / name));
        std::printf("    view: %s\n", pathUtf8(tempRoot() / name).c_str());
        window.destroy();
    };
    shot(host, L"chat-host.png");
    // the File panel with both permissions, then on its shared folder tab
    const fs::path shared = tempRoot() / L"view" / L"world";
    fs::create_directories(shared);
    pair->host->config().update([&](Settings& s) { s.sharedFolder = pathUtf8(shared); });
    host->setPermissions({true, false, false, true, false, true});
    CHECK(waitFor([&] { return session->snapshot().permissions.shared; }, 5000));
    auto files = [&](const wchar_t* name, float clickX) {
        FilesWindow window;
        window.session = session;
        ui::WindowOptions o;
        o.width = 360;
        o.height = 520;
        o.toolWindow = true;
        o.noActivate = true;
        REQUIRE(window.create(o));
        SetWindowPos(window.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        window.show(false);
        auto pump = [](unsigned ms) {
            const uint64_t end = steadyMs() + ms;
            while (steadyMs() < end) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
                Sleep(10);
            }
        };
        pump(400);
        if (clickX > 0) {
            const float scale = GetDpiForWindow(window.hwnd()) / 96.0f;
            const LPARAM at = MAKELPARAM(static_cast<int>(clickX * scale), static_cast<int>(33 * scale));
            // allowed controls only: posted messages count as remote while control is granted
            PostMessageW(window.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, at);
            PostMessageW(window.hwnd(), WM_LBUTTONUP, 0, at);
            pump(900);
        }
        CHECK(saveWindow(window.hwnd(), tempRoot() / name));
        std::printf("    view: %s\n", pathUtf8(tempRoot() / name).c_str());
        window.destroy();
    };
    {
        FilesWindow owner;
        owner.session = host;
        owner.hostSide = true;
        ui::WindowOptions o;
        o.width = 360;
        o.height = 420;
        o.toolWindow = true;
        o.noActivate = true;
        host->setPermissions({true, false, false, false, false, true});
        Sleep(500);
        REQUIRE(owner.create(o));
        SetWindowPos(owner.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        owner.show(false);
        const uint64_t end = steadyMs() + 500;
        while (steadyMs() < end) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            Sleep(10);
        }
        CHECK(saveWindow(owner.hwnd(), tempRoot() / L"files-host.png"));
        std::printf("    view: %s\n", pathUtf8(tempRoot() / L"files-host.png").c_str());
        owner.destroy();
        host->setPermissions({true, false, false, true, false, true});
        Sleep(500);
    }
    writeFileAtomic(host->localFolder() / L"per te.txt", "x", 1);
    fs::create_directories(host->localFolder() / L"Foto");
    files(L"files-shared.png", 285);
    files(L"files-computer.png", 180);
    shot(session, L"chat-viewer.png");
    session->disconnect();
    CHECK(waitNoHost(*pair->host));
}

// ---------------------------------------------------------------- automatic keyboard

void testKeyboard() {
    using input::KeyResult;
    // an invented layout: the key "Q" writes ж, Shift Ж, AltGr @; the key "E" is a dead
    // accent that combines with "A"; nothing is loaded or changed on this computer
    static bool accent;
    accent = false;
    const input::CharMap map = [](DWORD vk, DWORD, bool shift, bool altGr, bool caps, wchar_t* out, int) {
        if (vk == 'Q') {
            out[0] = altGr ? L'@' : (shift != caps) ? L'Ж' : L'ж';
            return 1;
        }
        if (vk == 'E') {
            accent = true;
            return -1;
        }
        if (vk == 'A') {
            out[0] = accent ? L'á' : L'a';
            accent = false;
            return 1;
        }
        if (vk == 'U') {  // a character outside the basic plane
            out[0] = 0xD83D;
            out[1] = 0xDE00;
            return 2;
        }
        if (vk == VK_RETURN) {
            out[0] = L'\r';
            return 1;
        }
        return 0;
    };
    input::KeyboardSender sender;
    auto press = [&](DWORD vk, bool down, bool characters = true, DWORD scan = 0, bool caps = false) {
        input::LocalKey k;
        k.vk = vk;
        k.scan = scan ? scan : 0x10;
        k.down = down;
        k.capsLock = caps;
        return sender.key(k, map, characters);
    };
    auto isText = [](const InputEvent& e, wchar_t c) {
        return e.type == static_cast<uint8_t>(InputType::Text) && static_cast<uint16_t>(e.data) == c;
    };
    auto isKey = [](const InputEvent& e, DWORD vk, bool down) {
        return e.type == static_cast<uint8_t>(InputType::Key) && e.vk == vk && !!(e.flags & kInputDown) == down;
    };
    // a character, then its release which needs nothing
    KeyResult r = press('Q', true);
    CHECK(r.consume && r.events.size() == 1 && isText(r.events[0], L'ж'));
    r = press('Q', false);
    CHECK(r.consume && r.events.empty());
    r = press('Q', true, true, 0, true);
    CHECK(r.events.size() == 1 && isText(r.events[0], L'Ж'));
    press('Q', false);
    // Shift travels as a key and also chooses the character
    r = press(VK_LSHIFT, true);
    CHECK(r.events.size() == 1 && isKey(r.events[0], VK_LSHIFT, true));
    r = press('Q', true);
    CHECK(r.events.size() == 1 && isText(r.events[0], L'Ж'));
    press('Q', false);
    r = press(VK_LSHIFT, false);
    CHECK(r.events.size() == 1 && isKey(r.events[0], VK_LSHIFT, false));
    // AltGr never reaches the other computer when it only chooses a character
    CHECK(press(VK_LCONTROL, true, true, 0x21D).events.empty());
    CHECK(press(VK_RMENU, true).events.empty());
    r = press('Q', true);
    CHECK(r.events.size() == 1 && isText(r.events[0], L'@'));
    press('Q', false);
    CHECK(press(VK_LCONTROL, false, true, 0x21D).events.empty());
    CHECK(press(VK_RMENU, false).events.empty());
    CHECK(!sender.holding());
    // ...but it does when a key without a character follows
    press(VK_LCONTROL, true, true, 0x21D);
    press(VK_RMENU, true);
    r = press(VK_LEFT, true);
    CHECK(r.events.size() == 2 && isKey(r.events[0], VK_RMENU, true) && isKey(r.events[1], VK_LEFT, true));
    press(VK_LEFT, false);
    press(VK_LCONTROL, false, true, 0x21D);
    r = press(VK_RMENU, false);
    CHECK(r.events.size() == 1 && isKey(r.events[0], VK_RMENU, false));
    // dead key, then the composed letter
    CHECK(press('E', true).events.empty());
    CHECK(press('E', false).consume);
    r = press('A', true);
    CHECK(r.events.size() == 1 && isText(r.events[0], L'á'));
    press('A', false);
    r = press('U', true);
    CHECK(r.events.size() == 2 && isText(r.events[0], 0xD83D) && isText(r.events[1], 0xDE00));
    press('U', false);
    // special keys stay keys, with their scan code
    r = press(VK_RETURN, true, true, 0x1C);
    CHECK(r.events.size() == 1 && isKey(r.events[0], VK_RETURN, true) && r.events[0].scan == 0x1C);
    r = press(VK_RETURN, false, true, 0x1C);
    CHECK(r.events.size() == 1 && isKey(r.events[0], VK_RETURN, false));
    // a shortcut is sent by meaning, not by position
    press(VK_LCONTROL, true, true, 0x1D);
    r = press('Q', true);
    CHECK(r.events.size() == 1 && isKey(r.events[0], 'Q', true) && r.events[0].scan == 0);
    r = press('Q', false);
    CHECK(r.events.size() == 1 && isKey(r.events[0], 'Q', false) && r.events[0].scan == 0);
    press(VK_LCONTROL, false, true, 0x1D);
    // lock keys stay local while characters are being typed here
    CHECK(!press(VK_CAPITAL, true).consume && !press(VK_CAPITAL, false).consume);
    // a release of something pressed before is left to this computer
    CHECK(!press('Z', false).consume);
    // same layout (or physical mode): every key as it is, Caps Lock included
    for (DWORD vk : {static_cast<DWORD>('Q'), static_cast<DWORD>(VK_CAPITAL)}) {
        r = press(vk, true, false, 0x10);
        CHECK(r.consume && r.events.size() == 1 && isKey(r.events[0], vk, true) && r.events[0].scan == 0x10);
        r = press(vk, false, false, 0x10);
        CHECK(r.events.size() == 1 && isKey(r.events[0], vk, false));
    }
    CHECK(!sender.holding());

    // the controlled side types characters whatever its layout; captured, not injected
    std::vector<INPUT> typed;
    {
        input::InputInjector injector([&](INPUT* e, UINT n) { typed.insert(typed.end(), e, e + n); });
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::Text);
        e.flags = kInputDown;
        for (wchar_t c : {L'ж', static_cast<wchar_t>(0xD83D), static_cast<wchar_t>(0xDE00), L'\r'}) {
            e.data = static_cast<int16_t>(c);
            injector.apply(e);
        }
    }
    REQUIRE(typed.size() == 6);  // one character, one pair, and no control codes
    CHECK(typed[0].ki.wScan == L'ж' && typed[0].ki.dwFlags == KEYEVENTF_UNICODE);
    CHECK(typed[1].ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
    CHECK(typed[2].ki.wScan == 0xD83D && typed[3].ki.wScan == 0xDE00 && typed[3].ki.dwFlags == KEYEVENTF_UNICODE);
    CHECK(typed[4].ki.wScan == 0xD83D && (typed[5].ki.dwFlags & KEYEVENTF_KEYUP));
    CHECK(typed[0].ki.dwExtraInfo == input::kInjectedTag);

    // the real layout in use here, read without touching the keyboard state
    const HKL layout = GetKeyboardLayout(0);
    const auto real = input::layoutCharMap(layout, false);
    wchar_t out[8] = {};
    const DWORD scan = MapVirtualKeyExW('A', MAPVK_VK_TO_VSC, layout);
    const int n = real('A', scan, false, false, false, out, 8);
    std::printf("    layout %08x writes U+%04X for the A key\n", input::layoutId(layout),
                static_cast<unsigned>(out[0]));
    CHECK(n == 1 && out[0] != 0);
}

// ---------------------------------------------------------------- updates

// A stand-in for GitHub: nothing leaves this computer.
struct FakeGitHub {
    std::mutex mutex;
    std::string version = "9.0.0", content = "pretend setup 9.0.0", signature;
    std::string assetPrefix = "https://api.github.com/repos/owner/app/releases/assets/";
    int status = 200;  // of the request for the latest release
    int signedIn = 0;  // requests that carried an authorisation: none should
    std::vector<std::string> seen;
    update::HttpResponse operator()(const update::HttpRequest& r) {
        std::lock_guard lock(mutex);
        seen.push_back(r.url);
        for (const auto& header : r.headers) signedIn += header.first == "Authorization";
        if (r.url == "https://api.github.com/repos/owner/app/releases/latest") {
            if (status != 200) return {status, "{}", ""};
            const std::string name = "FeliDesk-Setup-" + version + ".exe";
            const Json release = {{"tag_name", "v" + version},
                                  {"assets", Json::array({{{"name", name}, {"url", assetPrefix + "1"}},
                                                          {{"name", name + ".sig"}, {"url", assetPrefix + "2"}}})}};
            return {200, release.dump(), ""};
        }
        if (r.url == assetPrefix + "2") return {200, signature + "\n", ""};
        if (r.url == assetPrefix + "1") {
            DWORD n = 0;
            if (r.file) WriteFile(r.file, content.data(), static_cast<DWORD>(content.size()), &n, nullptr);
            return {200, "", ""};
        }
        return {404, "{}", ""};
    }
};

void testUpdates() {
    using update::State;
    CHECK(*update::compareVersions("1.5.0", "1.4.9") > 0 && *update::compareVersions("1.10.0", "1.9.9") > 0);
    CHECK(*update::compareVersions("1.4.0", "1.4") == 0 && *update::compareVersions("1.4.0", "1.4.1") < 0);
    for (const char* bad : {"", "1.", ".1", "1..2", "1.a", "v1.0", "1.0-beta", "1.2.3.4.5"})
        CHECK(!update::compareVersions(bad, "1.0.0"));
    CHECK(update::httpsHost("https://GitHub.com/x") == "github.com");
    CHECK(update::httpsHost("http://github.com/x").empty() && update::httpsHost("https://a@evil.example/").empty());
    // redirects: the authorisation never reaches another server, nor plain http
    std::vector<std::pair<std::string, bool>> hops;
    auto redirecting = [&](const update::HttpRequest& r) -> update::HttpResponse {
        bool auth = false;
        for (const auto& h : r.headers) auth = auth || h.first == "Authorization";
        hops.push_back({r.url, auth});
        if (r.url == "https://api.example/a") return {302, "", "https://api.example/b"};
        if (r.url == "https://api.example/b") return {302, "", "https://files.example/c"};
        if (r.url == "https://api.example/plain") return {302, "", "http://api.example/b"};
        return {200, "done", ""};
    };
    update::HttpRequest ask;
    ask.url = "https://api.example/a";
    ask.headers = {{"Authorization", "Bearer secret"}};
    CHECK(update::httpsFollow(ask, redirecting).body == "done");
    CHECK(hops.size() == 3 && hops[0].second && hops[1].second && !hops[2].second);
    ask.url = "https://api.example/plain";
    CHECK(update::httpsFollow(ask, redirecting).status == 0);

    const auto key = crypto::Identity::generate();
    auto github = std::make_shared<FakeGitHub>();
    auto signFor = [&](const std::string& version, const std::string& content) {
        const auto digest = crypto::sha256(content.data(), content.size());
        return base64Encode(key->sign(update::signedMessage(version, hexEncode(digest.data(), digest.size()))));
    };
    github->signature = signFor(github->version, github->content);
    const fs::path dir = tempRoot() / L"update";
    fs::create_directories(dir);
    std::atomic<int> launched{0};
    std::string installed;
    auto options = [&] {
        update::Options o;
        o.dataDirectory = dir;
        o.currentVersion = "1.5.0";
        o.repository = "owner/app";
        o.publicKey = key->publicKey();
        o.transport = [github](const update::HttpRequest& r) { return (*github)(r); };
        o.launch = [&](const fs::path& setup) {
            const auto raw = readFile(setup);
            installed = raw ? std::string(raw->begin(), raw->end()) : std::string();
            ++launched;
            return true;
        };
        o.pollUnitMs = 20;
        return o;
    };
    auto in = [](update::Updater& u, State s) { return waitFor([&] { return u.snapshot().state == s; }, 5000); };
    {
        update::Options off = options();
        off.publicKey.clear();
        CHECK(update::Updater(off, {}).snapshot().state == State::Unavailable);
        off = options();
        off.enabled = false;
        CHECK(update::Updater(off, {}).snapshot().state == State::Unavailable);
        off = options();
        off.repository.clear();
        CHECK(update::Updater(off, {}).snapshot().state == State::Unavailable);
    }
    // the sign-in kept by earlier versions goes away
    CHECK(writeFileAtomic(dir / L"github.bin", "old", 3));
    {
        update::Updater u(options(), {});
        CHECK(!fs::exists(dir / L"github.bin"));
        CHECK(u.snapshot().state == State::UpToDate);
        u.check();
        CHECK(in(u, State::Available) && u.snapshot().latest == "9.0.0");
        CHECK(launched == 0);  // nothing is installed on its own
        // a later look that fails leaves what was found
        {
            std::lock_guard l(github->mutex);
            github->status = 500;
        }
        u.check();
        CHECK(waitFor([&] { return u.snapshot().error == "network"; }, 5000));
        CHECK(u.snapshot().state == State::Available);
        {
            std::lock_guard l(github->mutex);
            github->status = 200;
        }
        u.install();
        CHECK(in(u, State::Installing));
        CHECK(launched == 1 && installed == github->content);
    }    auto refusedInstall = [&](const char* what) {
        update::Updater u(options(), {});
        u.check();
        CHECK(in(u, State::Available));
        u.install();
        CHECK(waitFor([&] { return u.snapshot().error == "signature"; }, 5000));
        CHECK(launched == 1);
        std::error_code ec;
        CHECK(fs::is_empty(dir / L"updates", ec));
        std::printf("    %s: refused\n", what);
    };
    github->content = "something else";  // altered file, old signature
    refusedInstall("altered setup");
    github->signature = signFor("1.0.0", github->content);  // an old release passed off as new
    refusedInstall("signature of another version");
    const auto other = crypto::Identity::generate();
    const auto digest = crypto::sha256(github->content.data(), github->content.size());
    github->signature =
        base64Encode(other->sign(update::signedMessage("9.0.0", hexEncode(digest.data(), digest.size()))));
    refusedInstall("signature of another key");
    auto settles = [&](State expected, const std::string& error) {
        update::Updater u(options(), {});
        const size_t before = [&] { std::lock_guard l(github->mutex); return github->seen.size(); }();
        u.check();
        CHECK(waitFor([&] {
            std::lock_guard l(github->mutex);
            return github->seen.size() > before;
        }, 5000));
        Sleep(300);
        CHECK(u.snapshot().state == expected && u.snapshot().error == error);
    };
    github->version = "1.4.0";  // older
    settles(State::UpToDate, "");
    github->version = "9.0.0";
    const std::string prefix = github->assetPrefix;
    github->assetPrefix = "https://evil.example/assets/";  // files outside the repository
    settles(State::UpToDate, "");
    github->assetPrefix = prefix;
    github->status = 404;  // nothing published, or no longer public
    settles(State::UpToDate, "access");
    for (const int tooMany : {403, 429}) {
        github->status = tooMany;
        settles(State::UpToDate, "limit");
    }
    github->status = 502;
    settles(State::UpToDate, "network");
    CHECK(github->signedIn == 0);
    if (gStun) {  // one real, anonymous HTTPS request
        update::HttpRequest real;
        real.url = "https://api.github.com/repos/maxim-cognigni/FeliDesk/releases/latest";
        real.headers = {{"Accept", "application/vnd.github+json"}};
        const auto answer = update::httpsFollow(real, update::httpsExchange);
        std::printf("    real HTTPS request to GitHub: status %d\n", answer.status);
        CHECK(answer.status == 404 || answer.status == 200 || answer.status == 403);
    }
}

// ---------------------------------------------------------------- hostile input

struct PeerAccess : SessionBase {
    static std::shared_ptr<net::Peer> of(SessionBase& session) { return (session.*(&PeerAccess::peer))(); }
};

// A registered device that writes to the rendezvous server exactly what it is told to.
struct RawDevice {
    std::shared_ptr<rtc::WebSocket> socket = std::make_shared<rtc::WebSocket>();
    std::shared_ptr<crypto::Identity> identity = crypto::Identity::generate();
    std::mutex mutex;
    std::vector<std::string> received;

    std::string waitFor_(const std::string& type) {
        std::string found;
        waitFor([&] {
            std::lock_guard lock(mutex);
            for (const auto& m : received)
                if (const Json j = parseJson(m); j.is_object() && j.value("t", "") == type) found = m;
            return !found.empty();
        }, 5000);
        return found;
    }
    bool join(uint16_t port, const std::string& key) {
        socket->onMessage([this](rtc::message_variant data) {
            if (auto text = std::get_if<std::string>(&data)) {
                std::lock_guard lock(mutex);
                received.push_back(*text);
            }
        });
        socket->open("ws://127.0.0.1:" + std::to_string(port));
        const std::string challenge = waitFor_("challenge");
        if (challenge.empty()) return false;
        const std::string nonce = parseJson(challenge).value("nonce", "");
        const std::string pub = base64Encode(identity->publicKey());
        const auto mac = crypto::hmacSha256(Bytes(key.begin(), key.end()), "FeliDesk-server-v1\n" + nonce + "\n" + pub);
        socket->send(Json{{"t", "register"},
                          {"pub", pub},
                          {"sig", base64Encode(identity->sign("FeliDesk-register-v1\n" + nonce))},
                          {"mac", base64Encode(mac.data(), mac.size())}}
                         .dump());
        return !waitFor_("registered").empty();
    }
    ~RawDevice() { socket->resetCallbacks(), socket->close(); }
};

std::string nestedJson(size_t depth) { return std::string(depth, '[') + std::string(depth, ']'); }

// Connections to a server on this computer that never say anything, from one of the
// addresses of the loopback network.
struct SilentConnections {
    std::vector<SOCKET> sockets;
    void open(uint16_t port, const std::string& from, int count) {
        for (int i = 0; i < count; ++i) {
            const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in local{}, to{};
            local.sin_family = to.sin_family = AF_INET;
            inet_pton(AF_INET, from.c_str(), &local.sin_addr);
            inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
            to.sin_port = htons(port);
            if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0 &&
                connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0) {
                u_long nonBlocking = 1;
                ioctlsocket(s, FIONBIO, &nonBlocking);
                sockets.push_back(s);
            } else {
                closesocket(s);
            }
        }
    }
    size_t stillOpen() const {
        size_t n = 0;
        for (const SOCKET s : sockets) {
            char c;
            const int got = recv(s, &c, 1, 0);
            n += got > 0 || (got < 0 && WSAGetLastError() == WSAEWOULDBLOCK);
        }
        return n;
    }
    ~SilentConnections() {
        for (const SOCKET s : sockets) closesocket(s);
    }
};

// A controlled computer announcing huge pictures and never completing them takes up only so
// much memory.
void checkWaitingVideo() {
    video::VideoReceiver receiver([] {}, [] {});
    std::vector<uint8_t> packet(sizeof(VideoChunkHeader) + kVideoChunkPayload, 0);
    size_t most = 0;
    for (uint32_t id = 1; id <= 24; ++id) {
        VideoChunkHeader h{};
        h.magic = 'V';
        h.frameId = id;
        h.frameBytes = static_cast<uint32_t>(kMaxFrameBytes);
        h.chunks = static_cast<uint16_t>((kMaxFrameBytes + kVideoChunkPayload - 1) / kVideoChunkPayload);
        h.width = 1920;
        h.height = 1080;
        memcpy(packet.data(), &h, sizeof h);
        receiver.push(packet.data(), packet.size());
        most = std::max(most, receiver.waitingBytes());
    }
    CHECK(most >= kMaxFrameBytes && most <= 64 * 1024 * 1024);
}
void testHostileInput() {
    // the limit itself
    CHECK(parseJson(R"({"a":[1,{"b":2}]})").is_object());
    CHECK(parseJson(nestedJson(kMaxJsonDepth)).is_array());
    CHECK(parseJson(nestedJson(kMaxJsonDepth + 1)).is_discarded());
    CHECK(parseJson(nestedJson(1000000)).is_discarded());
    CHECK(parseJson(std::string(1000000, '{')).is_discarded());
    // brackets inside text do not count
    const std::string brackets(200, '[');
    CHECK(parseJson("{\"a\":\"" + brackets + "\",\"b\":\"\\\"" + brackets + "\"}").is_object());
    for (const char* bad : {"", "{", "]]][[[", "{}[[[[", "\"unterminated"}) CHECK(parseJson(bad).is_discarded());

    // start-up libraries come from System32 only, and the side-by-side controls still load
    {
        const auto base = reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const auto& entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG];
        REQUIRE(entry.VirtualAddress != 0);
        const auto config = reinterpret_cast<const IMAGE_LOAD_CONFIG_DIRECTORY64*>(base + entry.VirtualAddress);
        CHECK(config->DependentLoadFlags == LOAD_LIBRARY_SEARCH_SYSTEM32);
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(GetModuleHandleW(L"comctl32.dll"), path, MAX_PATH);
        CHECK(std::wstring(path).find(L"WinSxS") != std::wstring::npos);
    }

    checkWaitingVideo();

    auto pair = Pair::create(L"hostile");
    REQUIRE(pair->online());

    // silent connections, without the key: one address gets only a few places, and however
    // many addresses open them, a device still gets in
    {
        const std::string key = pair->host->config().settings().serverKey;
        SilentConnections one;
        one.open(pair->port, "127.0.0.2", 260);
        Sleep(800);
        CHECK(one.sockets.size() == 260 && one.stillOpen() <= 16);
        RawDevice first;
        CHECK(first.join(pair->port, key));
        SilentConnections many;
        for (int i = 3; i < 23; ++i) many.open(pair->port, "127.0.0." + std::to_string(i), 16);
        Sleep(800);
        CHECK(many.sockets.size() == 320 && many.stillOpen() <= 128);
        RawDevice second;
        CHECK(second.join(pair->port, key));
    }
    // the server: a device that knows the key, approved by nobody
    {
        RawDevice stranger;
        REQUIRE(stranger.join(pair->port, pair->host->config().settings().serverKey));
        const std::string deep = nestedJson(30000);
        for (const std::string& to : {stranger.identity->id(), pair->host->myId()})
            stranger.socket->send("{\"t\":\"relay\",\"to\":\"" + to + "\",\"env\":{\"a\":" + deep + "}}");
        stranger.socket->send("{\"t\":\"relay\",\"to\":\"" + stranger.identity->id() + "\",\"env\":{\"still\":1}}");
        const std::string echo = stranger.waitFor_("relay");
        CHECK(echo.find("still") != std::string::npos);
    }

    // a session: the guest may only watch, then each side sends deeply nested messages
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    REQUIRE(waitState(v, ViewerState::WaitingApproval));
    auto early = PeerAccess::of(*v);
    REQUIRE(early != nullptr);
    CHECK(early->sendText(net::Chan::Control, "{\"t\":\"chat\",\"text\":" + nestedJson(7000) + "}"));
    Permissions viewOnly{};
    viewOnly.view = true;
    viewOnly.control = viewOnly.audio = viewOnly.files = viewOnly.clipboard = viewOnly.shared = false;
    pair->host->hostSession()->approve(viewOnly, false);
    REQUIRE(waitState(v, ViewerState::Active));
    auto host = pair->host->hostSession();
    REQUIRE(host != nullptr);
    Sleep(500);
    const std::string deep = nestedJson(100000);
    for (const auto& peer : {PeerAccess::of(*v), PeerAccess::of(*host)}) {
        REQUIRE(peer != nullptr);
        for (const char* start : {"J{\"op\":\"offer\",\"tid\":77,\"chat\":true,\"files\":",
                                  "J{\"op\":\"offer\",\"tid\":78,\"files\":", "J{\"op\":\"pull\",\"paths\":"}) {
            const std::string message = start + deep + "}";
            CHECK(peer->sendBinary(net::Chan::File, message.data(), message.size()));
        }
        CHECK(peer->sendText(net::Chan::Control, "{\"t\":\"accepted\",\"list\":" + deep + ",\"perms\":" + deep + "}"));
    }
    Sleep(1000);
    // a monitor number outside the list the other computer sends is brought inside it
    for (const char* current : {"-1", "7", "4294967295", "-2147483648"}) {
        const std::string message = std::string("{\"t\":\"monitors\",\"list\":[{\"name\":\"a\",\"w\":640,\"h\":360},") +
                                    "{\"name\":\"b\",\"w\":640,\"h\":360}],\"current\":" + current + "}";
        const uint64_t before = steadyMs();
        CHECK(PeerAccess::of(*host)->sendText(net::Chan::Control, message));
        CHECK(waitFor([&] { return v->snapshot().monitors.size() == 2; }, 3000) && steadyMs() - before < 4000);
        Sleep(150);
        const int chosen = v->snapshot().preferences.monitor;
        CHECK(chosen >= 0 && chosen < 2);
    }
    // both programs are still here and the session still works
    v->sendChat("ancora qui");
    CHECK(waitFor([&] {
        const auto chat = host->chat();
        return !chat.empty() && chat.back().text == "ancora qui";
    }, 5000));
    host->sendChat("anche io");
    CHECK(waitFor([&] {
        const auto chat = v->chat();
        return !chat.empty() && chat.back().text == "anche io";
    }, 5000));
}

// ---------------------------------------------------------------- security audit

Permissions watchOnly() {
    Permissions p{};
    p.view = true;
    p.control = p.audio = p.files = p.clipboard = p.shared = false;
    return p;
}

// A computer that answers a connection request and at once says the session is accepted,
// without ever proving that it knows the code or password that was typed.
void checkHastyHost(Pair& pair, AuthMethod method) {
    RawDevice rogue;
    REQUIRE(rogue.join(pair.port, pair.host->config().settings().serverKey));
    net::EnvelopeVerifier verifier;
    std::shared_ptr<net::Peer> peer;
    std::string error;
    auto v = pair.viewer->connect({rogue.identity->id(), method, "ABCDEF", false}, error);
    REQUIRE(v != nullptr);
    size_t seen = 0;
    bool became = false;
    waitFor([&] {
        std::vector<std::string> fresh;
        {
            std::lock_guard lock(rogue.mutex);
            fresh.assign(rogue.received.begin() + seen, rogue.received.end());
            seen = rogue.received.size();
        }
        for (const auto& text : fresh) {
            const Json m = parseJson(text);
            if (!m.is_object() || m.value("t", "") != "relay") continue;
            const std::string from = m.value("from", "");
            const auto opened = verifier.open(m["env"], from, rogue.identity->id());
            if (!opened) continue;
            if (!peer && opened->body.value("k", "") == "offer") {
                net::PeerOptions options;
                options.offerer = false;
                options.sessionId = opened->body.value("sid", "");
                auto channel = std::make_shared<std::weak_ptr<net::Peer>>();
                net::Peer::Callbacks cb;
                cb.signal = [&rogue, from](const Json& body) {
                    rogue.socket->send(Json{{"t", "relay"},
                                            {"to", from},
                                            {"env", net::sealEnvelope(*rogue.identity, from, body)}}
                                           .dump());
                };
                cb.open = [channel] {
                    if (auto p = channel->lock())
                        p->sendText(net::Chan::Control,
                                    Json{{"t", "accepted"},
                                         {"perms", watchOnly().toJson()},
                                         {"token", base64Encode(Bytes(32, 7))},
                                         {"name", "Falso"}}
                                        .dump());
                };
                cb.lost = [](const std::string&) {};
                cb.message = [](net::Chan, rtc::message_variant&&) {};
                peer = net::Peer::create(options, std::move(cb));
                *channel = peer;
            }
            if (peer) peer->handleSignal(opened->body);
        }
        const auto state = v->snapshot().state;
        became = became || state == ViewerState::Active;
        return became || state == ViewerState::Ended;
    }, 15000);
    CHECK(!became);
    CHECK(waitState(v, ViewerState::Ended, 3000));
    if (peer) peer->close();
}

// A client of the rendezvous server that registers and then never reads again.
struct DeafDevice {
    SOCKET s = INVALID_SOCKET;
    std::shared_ptr<crypto::Identity> identity = crypto::Identity::generate();
    bool readExactly(void* out, int n) {
        auto p = static_cast<char*>(out);
        while (n > 0) {
            const int got = recv(s, p, n, 0);
            if (got <= 0) return false;
            p += got;
            n -= got;
        }
        return true;
    }
    std::string frame() {
        uint8_t head[2];
        if (!readExactly(head, 2)) return {};
        size_t n = head[1] & 127;
        if (n == 126) {
            uint8_t more[2];
            if (!readExactly(more, 2)) return {};
            n = static_cast<size_t>(more[0]) << 8 | more[1];
        }
        std::string body(n, '\0');
        return readExactly(body.data(), static_cast<int>(n)) ? body : std::string();
    }
    void sendFrame(const std::string& text) {  // a text frame with an all-zero mask
        std::string f{'\x81', static_cast<char>(0x80 | 126), static_cast<char>(text.size() >> 8),
                      static_cast<char>(text.size() & 255), 0, 0, 0, 0};
        f += text;
        send(s, f.data(), static_cast<int>(f.size()), 0);
    }
    bool join(uint16_t port, const std::string& key) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        const int tiny = 4096;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&tiny), sizeof tiny);
        const DWORD timeout = 5000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
        to.sin_port = htons(port);
        if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) != 0) return false;
        const std::string hello =
            "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
        send(s, hello.data(), static_cast<int>(hello.size()), 0);
        std::string answer;
        char c;
        while (answer.find("\r\n\r\n") == std::string::npos && answer.size() < 4000 && readExactly(&c, 1)) answer += c;
        const std::string nonce = parseJson(frame()).value("nonce", "");
        if (nonce.empty()) return false;
        const std::string pub = base64Encode(identity->publicKey());
        const auto mac = crypto::hmacSha256(Bytes(key.begin(), key.end()), "FeliDesk-server-v1\n" + nonce + "\n" + pub);
        sendFrame(Json{{"t", "register"},
                       {"pub", pub},
                       {"sig", base64Encode(identity->sign("FeliDesk-register-v1\n" + nonce))},
                       {"mac", base64Encode(mac.data(), mac.size())}}
                      .dump());
        return frame().find("registered") != std::string::npos;
    }
    ~DeafDevice() {
        if (s != INVALID_SOCKET) closesocket(s);
    }
};

void testAudit() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const std::string newLine = "\n", reversing = "\xE2\x80\xAE";  // U+202E, right to left override

    // names that would write false lines, or show a file's extension backwards
    const fs::path base = tempRoot() / L"names";
    CHECK(!safeJoin(base, "foto" + reversing + "gnp.exe"));
    CHECK(!safeJoin(base, "a\xC2\x85" "b.txt"));  // a C1 control character
    CHECK(safeJoin(base, "citt\xC3\xA0 \xE6\x96\x87.txt").has_value());

    // the server key is not kept as readable text
    {
        const fs::path dir = tempRoot() / L"sealed-key";
        const std::string key = "chiave-del-server-di-prova-0123456789";
        {
            Config c(dir);
            c.update([&](Settings& s) { s.serverKey = key; });
        }
        const auto raw = readFile(dir / L"settings.json");
        REQUIRE(raw.has_value());
        CHECK(std::string(raw->begin(), raw->end()).find(key) == std::string::npos);
        CHECK(Config(dir).settings().serverKey == key);
        // the readable key of earlier versions is still understood, and sealed at the next save
        const std::string old = Json{{"settings", {{"serverKey", key}}}}.dump();
        writeFileAtomic(dir / L"settings.json", old.data(), old.size());
        Config c(dir);
        CHECK(c.settings().serverKey == key);
        c.update([](Settings& s) { s.fps = 30; });
        const auto again = readFile(dir / L"settings.json");
        CHECK(again && std::string(again->begin(), again->end()).find(key) == std::string::npos);
    }

    // only files that really are common pictures reach the decoders of Windows
    {
        const fs::path dir = tempRoot() / L"pictures";
        fs::create_directories(dir);
        auto is = [&](const std::string& content) {
            writeFileAtomic(dir / L"x.png", content.data(), content.size());
            return files::pictureContent(dir / L"x.png");
        };
        CHECK(is(std::string("\x89PNG\r\n\x1a\n", 8) + "...."));
        CHECK(is("\xff\xd8\xff\xe0 jpeg") && is("GIF89a..") && is("BM......") && is("RIFF....WEBPVP8 "));
        CHECK(!is("II*. a TIFF under another name") && !is("RIFF....WAVEfmt ") && !is("<svg></svg>") && !is(""));
    }

    // the relay rules, also for the addresses this computer has no way to try
    {
        auto ip = [](const char* text) { return *net::parseIp(text); };
        net::RelayRules rules;
        rules.own = {{ip("192.168.1.10"), 24}, {ip("2001:db8:1::10"), 64}, {ip("203.0.113.9"), 24}};
        rules.devices = {ip("192.168.1.20"), ip("2001:db8:1::20"), ip("100.100.1.2")};
        rules.relayBegin = 40000;
        rules.relayEnd = 40010;
        auto may = [&](const char* to, uint16_t port) { return net::relayAllowed(ip(to), port, rules); };
        CHECK(may("192.168.1.10", 50000) && may("192.168.1.20", 61000) && may("100.100.1.2", 55000));
        CHECK(may("192.168.1.10", 40005) && !may("192.168.1.10", 40011) && !may("192.168.1.10", 3389));
        CHECK(!may("192.168.1.1", 50000) && !may("192.168.1.20", 1900) && !may("10.0.0.1", 50000));
        CHECK(may("2001:db8:1::20", 50000) && !may("2001:db8:1::1", 50000) && may("2001:db8:2::1", 50000));
        CHECK(!may("::1", 50000) && !may("fe80::1%4", 50000) && !may("ff02::1", 50000) && !may("fd00::1", 50000));
        CHECK(!may("::ffff:127.0.0.1", 50000) && !may("::ffff:192.168.1.1", 50000));
        CHECK(may("198.51.100.7", 3478) && !may("198.51.100.7", 443) && !may("203.0.113.1", 50000));
        CHECK(!net::parseIp("not an address") && net::parseIp("[::1]") == net::parseIp("::1"));
    }

    // the log stays within its size while the program runs, not only at the next start
    {
        const fs::path log = tempRoot() / L"rotation" / L"x.log";
        logInit(log);
        const std::string line(1000, 'x');
        for (int i = 0; i < 5000; ++i) logWrite("INFO ", line);
        std::error_code ec;
        CHECK(fs::file_size(log, ec) < 3 * 1024 * 1024);
        logInit(tempRoot() / L"tests.log");
    }

    // a program answering in the other computer's place skips the proof of code or password
    {
        auto pair = Pair::create(L"hasty");
        REQUIRE(pair->online());
        checkHastyHost(*pair, AuthMethod::Code);
        checkHastyHost(*pair, AuthMethod::Password);
    }

    // the server stops keeping messages for a device that does not read them
    {
        auto pair = Pair::create(L"deaf");
        REQUIRE(pair->online());
        const std::string key = pair->host->config().settings().serverKey;
        DeafDevice deaf;
        REQUIRE(deaf.join(pair->port, key));
        RawDevice talker;
        REQUIRE(talker.join(pair->port, key));
        const std::string message = Json{{"t", "relay"},
                                         {"to", deaf.identity->id()},
                                         {"env", {{"filler", std::string(60000, 'x')}}}}
                                        .dump();
        for (int i = 0; i < 150; ++i) {
            talker.socket->send(message);
            Sleep(30);
        }
        CHECK(!talker.waitFor_("undeliverable").empty());  // the rest is refused
    }

    // locking after a session cannot be dodged by asking to reconnect and then giving up
    {
        auto pair = Pair::create(L"lock");
        REQUIRE(pair->online());
        pair->host->config().update([](Settings& s) { s.lockAfterSession = true; });
        auto v = pair->connect(AuthMethod::Ask, "");
        REQUIRE(v != nullptr);
        REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
        pair->host->hostSession()->approve(watchOnly(), false);
        REQUIRE(waitState(v, ViewerState::Active));
        const std::string host = pair->host->myId(), sid = "0123456789abcdef";
        Engine& attacker = *pair->viewer;
        attacker.executor().invoke(
            [&] { attacker.sendSignal(host, {{"k", "offer"}, {"sid", sid}, {"resume", true}, {"sdp", "v=0"}}); });
        Sleep(300);
        v->disconnect();
        attacker.executor().invoke([&] { attacker.sendSignal(host, {{"k", "bye"}, {"sid", sid}}); });
        CHECK(waitNoHost(*pair->host));
        CHECK(pair->locks == 1);
    }

    // switching unattended access on again from a request brings back only that device
    {
        auto pair = Pair::create(L"reactivate");
        REQUIRE(pair->online());
        pair->host->setUnattendedPassword("password-vecchia-123");
        TrustedEntry earlier;
        earlier.publicKey = base64Encode(crypto::Identity::generate()->publicKey());
        earlier.name = "Di prima";
        pair->host->config().trust(earlier);
        pair->host->config().update([](Settings& s) { s.unattendedEnabled = false; });
        auto v = pair->connect(AuthMethod::Ask, "");
        REQUIRE(v != nullptr);
        REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
        pair->host->hostSession()->approve(watchOnly(), true);
        REQUIRE(waitState(v, ViewerState::Active));
        CHECK(pair->host->config().settings().unattendedEnabled);
        CHECK(pair->host->config().settings().unattendedSecret.empty());
        CHECK(pair->host->config().trusted().size() == 1);
        v->disconnect();
        CHECK(waitNoHost(*pair->host));
    }

    // before the owner has answered, only the few small messages of the request are taken
    for (const bool many : {false, true}) {
        auto pair = Pair::create(many ? L"early-many" : L"early-large");
        REQUIRE(pair->online());
        auto v = pair->connect(AuthMethod::Ask, "");
        REQUIRE(v != nullptr);
        REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
        REQUIRE(waitState(v, ViewerState::WaitingApproval));
        auto peer = PeerAccess::of(*v);
        REQUIRE(peer != nullptr);
        if (many)
            for (int i = 0; i < 600; ++i) peer->sendText(net::Chan::Control, "{\"t\":\"x\"}");
        else
            peer->sendText(net::Chan::Control, "{\"t\":\"x\",\"filler\":\"" + std::string(1 << 20, 'x') + "\"}");
        CHECK(waitNoHost(*pair->host, 5000));
    }

    // the name a computer gives itself is shown as one plain line
    {
        const std::string evil = "Maria" + newLine + "(verificata)" + reversing + "gnp";
        auto pair = Pair::create(L"evil-name", [&](Settings& s) { s.deviceName = evil; });
        REQUIRE(pair->online());
        auto v = pair->connect(AuthMethod::Ask, "");
        REQUIRE(v != nullptr);
        REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
        const std::string shown = pair->host->hostSession()->snapshot().peerName;
        CHECK(shown.rfind("Maria", 0) == 0 && shown.find(newLine) == std::string::npos &&
              shown.find(reversing) == std::string::npos);
        v->disconnect();
        CHECK(waitNoHost(*pair->host));
    }
    WSACleanup();
}

// ---------------------------------------------------------------- audio of single applications

// Plays a very faint tone from this process until destroyed.
struct FaintTone {
    std::atomic<bool> stop{false};
    std::atomic<float> sessionVolume{1.0f};
    std::atomic<bool> playing{false};
    std::thread thread{[this] {
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IMMDeviceEnumerator> enumerator;
            ComPtr<IMMDevice> device;
            ComPtr<IAudioClient> client;
            ComPtr<IAudioRenderClient> render;
            ComPtr<ISimpleAudioVolume> volume;
            WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0};
            UINT32 size = 0;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                           IID_PPV_ARGS(&enumerator))) &&
                SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                           reinterpret_cast<void**>(client.GetAddressOf()))) &&
                SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                             AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                             2'000'000, 0, &f, nullptr)) &&
                SUCCEEDED(client->GetBufferSize(&size)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))) &&
                SUCCEEDED(client->GetService(IID_PPV_ARGS(&volume))) && SUCCEEDED(client->Start())) {
                playing = true;
                double phase = 0;
                float applied = 1.0f;
                while (!stop) {
                    if (const float wanted = sessionVolume; wanted != applied)
                        volume->SetMasterVolume(applied = wanted, nullptr);
                    UINT32 padding = 0;
                    client->GetCurrentPadding(&padding);
                    const UINT32 frames = size - padding;
                    BYTE* out = nullptr;
                    if (frames && SUCCEEDED(render->GetBuffer(frames, &out))) {
                        auto samples = reinterpret_cast<float*>(out);
                        for (UINT32 i = 0; i < frames; ++i, phase += 6.283185307 * 440 / 48000)
                            samples[2 * i] = samples[2 * i + 1] = static_cast<float>(0.002 * std::sin(phase));
                        render->ReleaseBuffer(frames, 0);
                    }
                    Sleep(10);
                }
                volume->SetMasterVolume(1.0f, nullptr);
                client->Stop();
            }
        }
        CoUninitialize();
    }};
    ~FaintTone() {
        stop = true;
        thread.join();
    }
};

// Loudest sample captured during `ms`, after letting earlier audio go by.
float capturedPeak(audio::AppCapture& capture, unsigned ms) {
    std::deque<float> samples;
    for (uint64_t start = steadyMs(); steadyMs() - start < 400; Sleep(10)) capture.read(samples);
    samples.clear();
    for (uint64_t start = steadyMs(); steadyMs() - start < ms; Sleep(10)) capture.read(samples);
    float peak = 0;
    for (float v : samples) peak = std::max(peak, std::fabs(v));
    return peak;
}

void testAppAudio() {
    // grouping: helpers join their program, a program started by another shares its entry
    std::map<uint32_t, audio::ProcessEntry> processes;
    auto add = [&](uint32_t pid, uint32_t parent, const char* exe, uint64_t started) {
        processes[pid] = {pid, parent, exe, started};
    };
    add(1, 0, "explorer.exe", 1);
    add(10, 1, "browser.exe", 10);
    add(11, 10, "browser.exe", 11);   // plays for the browser
    add(20, 1, "game.exe", 20);
    add(30, 1, "chat.exe", 30);
    add(31, 30, "viewer.exe", 31);    // started by the chat program, also playing
    add(40, 50, "orphan.exe", 5);     // its parent number now belongs to a newer process
    add(50, 1, "newer.exe", 99);
    add(60, 1, "felidesk.exe", 60);
    const auto apps = audio::groupApps({{11, true}, {20, false}, {30, false}, {31, true}, {40, true}, {50, false},
                                        {60, true}, {1, true}, {999, true}},
                                       processes, 60);
    auto find = [&](const std::string& id) -> const audio::AppInfo* {
        for (const auto& a : apps)
            if (a.id == id) return &a;
        return nullptr;
    };
    CHECK(apps.size() == 5);
    REQUIRE(find("browser.exe") && find("game.exe") && find("chat.exe") && find("orphan.exe") && find("newer.exe"));
    CHECK(find("browser.exe")->processes == std::vector<uint32_t>{10} && find("browser.exe")->active);
    CHECK(!find("game.exe")->active);
    CHECK(find("chat.exe")->processes == std::vector<uint32_t>{30} && find("chat.exe")->active);
    CHECK(find("chat.exe")->name == "chat.exe + viewer.exe" && !find("viewer.exe"));

    // the mixing cushion
    audio::MixSource source;
    std::vector<float> out(960, 0.0f);
    source.samples.assign(960, 1.0f);
    audio::mixInto(source, 0.5f, out.data(), 480);
    CHECK(out[0] == 0.0f && source.samples.size() == 960);  // not enough yet
    source.samples.assign(1920, 1.0f);
    audio::mixInto(source, 0.5f, out.data(), 480);
    CHECK(out[0] == 0.5f && out[959] == 0.5f && source.samples.size() == 960);
    audio::mixInto(source, 0.25f, out.data(), 480);
    CHECK(out[0] == 0.75f && source.samples.empty() && source.started);
    source.samples.assign(200000, 1.0f);
    audio::mixInto(source, 0.0f, out.data(), 480);
    CHECK(source.samples.size() <= 960);  // a backlog is dropped

    std::printf("    capture of single applications: %s\n", audio::appCaptureSupported() ? "supported" : "NOT supported");
    for (const auto& a : audio::listApps())
        std::printf("    now playing or ready: %s%s\n", a.name.c_str(), a.active ? " (active)" : "");
    if (!gSound) {
        std::printf("    live capture skipped (run with --sound; plays a very faint tone)\n");
        return;
    }
    REQUIRE(audio::appCaptureSupported());
    PlaySoundW(nullptr, nullptr, 0);  // a system sound an earlier test started is part of this program
    Sleep(300);
    FaintTone tone;
    REQUIRE(waitFor([&] { return tone.playing.load(); }, 3000));
    // a second program that makes no sound
    wchar_t command[] = L"ping.exe -n 30 127.0.0.1";
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION other{};
    REQUIRE(CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                           &other));
    {
        auto mine = audio::AppCapture::open(GetCurrentProcessId());
        auto silent = audio::AppCapture::open(other.dwProcessId);
        REQUIRE(mine != nullptr && silent != nullptr);
        const float heard = capturedPeak(*mine, 800);
        const float elsewhere = capturedPeak(*silent, 500);
        tone.sessionVolume = 0.0f;  // as if muted in the Windows mixer on this computer
        Sleep(200);
        const float muted = capturedPeak(*mine, 800);
        std::printf("    tone 0.002: captured %.5f, other program %.5f, muted in Windows mixer %.5f\n", heard,
                    elsewhere, muted);
        CHECK(heard > 0.001f && heard < 0.003f);
        CHECK(elsewhere < 0.0001f);
    }
    TerminateProcess(other.hProcess, 0);
    CloseHandle(other.hThread);
    CloseHandle(other.hProcess);
}

// A second program that plays the faint tone: a copy of this one under another name.
struct ToneProgram {
    PROCESS_INFORMATION process{};
    ToneProgram() {
        const fs::path copy = tempRoot() / L"fdtone.exe";
        std::error_code ec;
        fs::copy_file(exePath(), copy, fs::copy_options::overwrite_existing, ec);
        std::wstring command = L"\"" + copy.native() + L"\" --tone";
        STARTUPINFOW startup{sizeof startup};
        CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                       &startup, &process);
    }
    ~ToneProgram() {
        if (!process.hProcess) return;
        TerminateProcess(process.hProcess, 0);
        WaitForSingleObject(process.hProcess, 3000);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
};

// The whole way: application, capture, mix, Opus, decoding. Every other application is
// muted in the mix, so only the tone program can be heard in it.
void testMixerSound() {
    if (!gSound) {
        std::printf("    skipped (run with --sound; plays a very faint tone)\n");
        return;
    }
    REQUIRE(audio::appCaptureSupported());
    ToneProgram tone;
    REQUIRE(tone.process.hProcess != nullptr);
    std::map<std::string, float> others;
    REQUIRE(waitFor([&] {
        bool found = false;
        for (const auto& app : audio::listApps(false)) {
            if (app.id == "fdtone.exe") found = true;
            else others[app.id] = 0.0f;
        }
        return found;
    }, 6000));
    std::mutex mutex;
    std::vector<float> heard;
    int error = 0;
    OpusDecoder* decoder = opus_decoder_create(48000, 2, &error);
    REQUIRE(decoder != nullptr);
    {
        audio::AudioSender sender([&](const Bytes& packet) {
            float pcm[960];
            std::lock_guard lock(mutex);
            const int n = opus_decode_float(decoder, packet.data() + sizeof(AudioPacketHeader),
                                            static_cast<opus_int32>(packet.size() - sizeof(AudioPacketHeader)), pcm,
                                            480, 0);
            if (n > 0) heard.insert(heard.end(), pcm, pcm + n * 2);
        });
        auto level = [&](float gain) {
            auto mix = others;
            mix["fdtone.exe"] = gain;
            if (mix.size() == 1 && gain >= 0.999f) mix["nothing.exe"] = 0.0f;  // keep the mixer on
            sender.setMix(mix);
            Sleep(1500);
            { std::lock_guard lock(mutex); heard.clear(); }
            Sleep(1000);
            std::lock_guard lock(mutex);
            double sum = 0;
            for (float v : heard) sum += static_cast<double>(v) * v;
            return heard.empty() ? 0.0 : std::sqrt(sum / heard.size());
        };
        if (others.empty()) others["nothing.exe"] = 0.0f;
        const double full = level(1.0f), quarter = level(0.25f), muted = level(0.0f), back = level(1.0f);
        std::printf("    tone in the mix (rms): full %.5f, 25%% %.5f, muted %.5f, again %.5f\n", full, quarter, muted,
                    back);
        CHECK(full > 0.0009 && full < 0.0022);  // a 0.002 sine has an rms of 0.0014
        CHECK(quarter > full * 0.15 && quarter < full * 0.4);
        CHECK(muted < full * 0.05);
        CHECK(back > full * 0.7);
        sender.setMix({});  // back to everything the computer plays
        Sleep(500);
    }
    opus_decoder_destroy(decoder);
}

// Between two engines: the list of applications, the choices and their memory.
void testMixerSession() {
    auto pair = Pair::create(L"mixer");
    REQUIRE(pair->online());
    auto start = [&](Permissions p) {
        auto v = pair->connect(AuthMethod::Ask, "");
        if (v && waitHost(*pair->host, HostState::AwaitingApproval)) pair->host->hostSession()->approve(p, false);
        if (v) waitState(v, ViewerState::Active);
        return v;
    };
    Permissions listen{};
    listen.view = listen.audio = true;
    listen.control = listen.files = listen.clipboard = listen.shared = false;
    auto v = start(listen);
    REQUIRE(v != nullptr && v->snapshot().state == ViewerState::Active);
    CHECK(v->snapshot().mixerSupported == audio::appCaptureSupported());
    CHECK(v->snapshot().apps.empty());  // nothing is told until the mixer is opened
    const std::string host = v->peerId();
    v->setVolume(0.4f);
    AppVolume half{0.5f, false}, off{1.0f, true};
    v->setAppVolume("someapp.exe", half);
    v->setAppVolume("other.exe", off);
    v->setAppVolume("third.exe", {1.0f, false});  // as it is: nothing to remember
    v->saveAudioChoices();
    CHECK(waitFor([&] {
        const auto saved = pair->viewer->config().audioChoices(host);
        return saved && saved->volume == 0.4f && saved->apps.size() == 2 && saved->apps.at("other.exe").muted;
    }, 3000));
    // read back from the file, as after a restart
    {
        Config reread(pair->viewer->config().directory());
        const auto saved = reread.audioChoices(host);
        REQUIRE(saved.has_value());
        CHECK(saved->volume == 0.4f && saved->muted && saved->apps.at("someapp.exe").volume == 0.5f);
    }
    if (audio::appCaptureSupported()) {
        v->watchApps(true);
        ToneProgram unused;  // present only if it opened an audio session; not required
        Sleep(2500);
        std::printf("    applications told to the viewer: %zu\n", v->snapshot().apps.size());
        v->watchApps(false);
    }
    // without the audio permission no names are told
    pair->host->hostSession()->setPermissions({true, false, false, false, false, false});
    CHECK(waitFor([&] { return !v->snapshot().permissions.audio; }, 3000));
    v->disconnect();
    REQUIRE(waitNoHost(*pair->host));
    auto again = start(listen);
    REQUIRE(again != nullptr);
    const auto snapshot = again->snapshot();
    CHECK(snapshot.volume == 0.4f && !snapshot.preferences.audio);
    again->disconnect();
}

// The volume panel drawn outside the screen, closed and with the mixer open.
void testAudioView() {
    if (!gViews) {
        std::printf("    skipped (run with --views)\n");
        return;
    }
    auto pair = Pair::create(L"audio-view");
    REQUIRE(pair->online());
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    Permissions listen{};
    listen.view = listen.audio = true;
    listen.control = listen.files = listen.clipboard = listen.shared = false;
    pair->host->hostSession()->approve(listen, false);
    REQUIRE(waitState(v, ViewerState::Active));
    Sleep(1200);
    ui::GfxCore::get();
    ui::SessionWindow window(v);
    ui::WindowOptions o;
    o.width = 900;
    o.height = 620;
    o.toolWindow = true;
    o.noActivate = true;
    REQUIRE(window.create(o));
    SetWindowPos(window.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    window.show(false);
    auto pump = [&](unsigned ms) {
        const uint64_t end = steadyMs() + ms;
        while (steadyMs() < end) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            Sleep(10);
            window.refresh();
            Sleep(20);
        }
    };
    const float scale = GetDpiForWindow(window.hwnd()) / 96.0f;
    RECT client{};
    GetClientRect(window.hwnd(), &client);
    const float width = client.right / scale;
    auto click = [&](float x, float y) {
        const LPARAM at = MAKELPARAM(static_cast<int>(x * scale), static_cast<int>(y * scale));
        PostMessageW(window.hwnd(), WM_MOUSEMOVE, 0, at);
        pump(100);
        PostMessageW(window.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, at);
        pump(100);
        PostMessageW(window.hwnd(), WM_LBUTTONUP, 0, at);
        pump(300);
    };
    auto shot = [&](const wchar_t* name) {
        CHECK(saveWindow(window.hwnd(), tempRoot() / name));
        std::printf("    view: %s\n", pathUtf8(tempRoot() / name).c_str());
    };
    pump(500);
    const bool multi = v->snapshot().monitors.size() > 1;
    const float bar = width / 2 - (8 + (11 + (multi ? 1 : 0)) * 42 + 2 * 13 + 2 + 52 + 8) / 2.0f;
    click(bar + 8 + (multi ? 2 : 1) * 42 + 18, 36);  // the video quality button
    shot(L"quality-popup.png");
    click(bar + 8 + (multi ? 2 : 1) * 42 + 18, 36);
    click(bar + 8 + (multi ? 3 : 2) * 42 + 18, 36);  // the volume button
    shot(L"audio-closed.png");
    click(width / 2, 188);  // "application mixer"
    pump(2500);
    shot(L"audio-mixer.png");
    std::printf("    applications listed: %zu\n", v->snapshot().apps.size());
    if (!v->snapshot().apps.empty()) {
        const std::string first = v->snapshot().apps.front().id;
        const float row = 70 + 12 + 18 + 6 + 36 + 4 + 16 + 8 + 36 + 8 + 22 + 18;
        click(width / 2, row);  // the slider of the first application, in the middle
        const auto choice = v->snapshot().apps.front().choice;
        std::printf("    %s set to %.2f\n", first.c_str(), choice.volume);
        CHECK(choice.volume > 0.3f && choice.volume < 0.7f && !choice.muted);
        CHECK(waitFor([&] { return pair->viewer->config().audioChoices(v->peerId()).has_value(); }, 2000));
        click(width / 2 - 190 + 14 + 17, row);  // its mute button
        CHECK(v->snapshot().apps.front().choice.muted);
        shot(L"audio-muted.png");
    }
    window.detach();
    window.destroy();
    v->disconnect();
}

// The mark as the interface draws it, outside the screen.
struct LogoWindow : ui::Window {
    void draw(ui::Ui& ui) override {
        background(ui.c);
        float x = 20;
        for (float size : {26.0f, 34.0f, 56.0f, 120.0f}) {
            ui.c.logo({x, 80 - size / 2, size, size});
            x += size + 28;
        }
    }
};

void testLogoView() {
    if (!gViews) {
        std::printf("    skipped (run with --views)\n");
        return;
    }
    ui::GfxCore::get();
    LogoWindow window;
    ui::WindowOptions o;
    o.width = 400;
    o.height = 180;
    o.toolWindow = true;
    o.noActivate = true;
    REQUIRE(window.create(o));
    SetWindowPos(window.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    window.show(false);
    const uint64_t end = steadyMs() + 700;
    while (steadyMs() < end) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        Sleep(10);
    }
    CHECK(saveWindow(window.hwnd(), tempRoot() / L"logo.png"));
    std::printf("    view: %s\n", pathUtf8(tempRoot() / L"logo.png").c_str());
    window.destroy();
}

// ---------------------------------------------------------------- news, update question, icons

void testNews() {
    const auto& all = ui::changelog();
    REQUIRE(!all.empty());
    CHECK(std::string(all.front().version) == FD_VERSION_STRING);  // every release writes its news
    for (size_t i = 0; i < all.size(); ++i) {
        CHECK(!all[i].added.empty() || !all[i].fixed.empty() || !all[i].removed.empty());
        if (i) CHECK(*update::compareVersions(all[i - 1].version, all[i].version) > 0);  // newest first
    }
    const auto since = ui::notesSince("1.6.0", "1.8.0");
    CHECK(since.size() == 2 && std::string(since[0]->version) == "1.8.0" && std::string(since[1]->version) == "1.7.0");
    CHECK(ui::notesSince("", FD_VERSION_STRING).size() == all.size());  // nothing known: everything
    CHECK(ui::notesSince("1.8.0", "1.8.0").empty() && ui::notesSince("9.0.0", "1.8.0").empty());
    CHECK(ui::notesSince("", "1.2.0").size() == 3);  // never what is not installed

    const fs::path dir = tempRoot() / L"news";
    {
        Config fresh(dir);
        CHECK(fresh.firstRun() && fresh.settings().seenVersion.empty() && fresh.settings().updatePopup);
        fresh.update([](Settings& v) { v.seenVersion = "1.8.0", v.updatePopup = false; });
    }
    {
        Config again(dir);
        CHECK(!again.firstRun() && again.settings().seenVersion == "1.8.0" && !again.settings().updatePopup);
    }
    // a profile of an older version is not a first run
    fs::remove(dir / L"settings.json");
    writeFileAtomic(dir / L"identity.bin", "x", 1);
    CHECK(!Config(dir).firstRun());
}

void testShortcuts() {
    const fs::path dir = tempRoot() / L"shortcuts";
    fs::create_directories(dir);
    const fs::path target = exePath(), other = dir / L"other.exe";
    const fs::path oldIcon = dir / L"felidesk-1.0.0.ico", newIcon = dir / L"felidesk-2.0.0.ico";
    for (const auto& f : {other, oldIcon, newIcon}) writeFileAtomic(f, "x", 1);
    const fs::path mine = dir / L"mine.lnk", theirs = dir / L"theirs.lnk";
    CHECK(ui::createShortcut(mine, target, oldIcon));
    CHECK(ui::createShortcut(theirs, other, oldIcon));
    CHECK(_wcsicmp(ui::shortcutIcon(mine).c_str(), oldIcon.c_str()) == 0);
    CHECK(ui::refreshShortcutIcon(mine, target, newIcon));
    CHECK(_wcsicmp(ui::shortcutIcon(mine).c_str(), newIcon.c_str()) == 0);
    // a shortcut to something else is left alone
    CHECK(!ui::refreshShortcutIcon(theirs, target, newIcon));
    CHECK(_wcsicmp(ui::shortcutIcon(theirs).c_str(), oldIcon.c_str()) == 0);
    CHECK(!ui::refreshShortcutIcon(dir / L"missing.lnk", target, newIcon));
}

// ---------------------------------------------------------------- the owner's mouse and the island

void testOwnerMouse() {
    input::OwnerMouse mouse;
    mouse.reset(POINT{100, 100});
    CHECK(!mouse.active(1000) && mouse.position() && mouse.position()->x == 100);
    // the viewer's movements and clicks never count
    mouse.event(true, WM_MOUSEMOVE, {500, 500}, 1000);
    mouse.event(true, WM_LBUTTONDOWN, {500, 500}, 1001);
    CHECK(!mouse.active(1002) && mouse.position()->x == 100);
    // a sensor trembling by a pixel is not use
    mouse.event(false, WM_MOUSEMOVE, {501, 500}, 2000);
    CHECK(!mouse.active(2001));
    // neither is a pixel now and then
    mouse.event(false, WM_MOUSEMOVE, {502, 500}, 3000);
    mouse.event(false, WM_MOUSEMOVE, {503, 500}, 4000);
    CHECK(!mouse.active(4001));
    // a real movement is, from where the viewer had left the pointer
    mouse.event(false, WM_MOUSEMOVE, {505, 500}, 5000);
    mouse.event(false, WM_MOUSEMOVE, {506, 500}, 5010);
    CHECK(mouse.active(5011) && mouse.position()->x == 506);
    // it lasts until the mouse rests for more than two seconds
    CHECK(mouse.active(5010 + input::OwnerMouse::kHoldMs - 1) && !mouse.active(5010 + input::OwnerMouse::kHoldMs));
    // while it lasts, the smallest movement extends it; the viewer's do not
    mouse.event(false, WM_MOUSEMOVE, {600, 500}, 10000);
    mouse.event(false, WM_MOUSEMOVE, {601, 500}, 11500);
    mouse.event(true, WM_MOUSEMOVE, {50, 50}, 13000);
    CHECK(mouse.active(13400) && !mouse.active(13600) && mouse.position()->x == 601);
    // a click or the wheel count at once
    mouse.event(false, WM_LBUTTONDOWN, {50, 50}, 20000);
    CHECK(mouse.active(20001) && mouse.position()->x == 50);
    mouse.event(false, WM_MOUSEWHEEL, {60, 50}, 30000);
    CHECK(mouse.active(30001));
    mouse.reset(std::nullopt);
    CHECK(!mouse.active(30002) && !mouse.position());

    // what the viewer may still do meanwhile
    auto event = [](InputType type, uint8_t flags = 0) {
        InputEvent e{};
        e.type = static_cast<uint8_t>(type);
        e.flags = flags;
        return e;
    };
    for (InputType type : {InputType::MouseMove, InputType::Wheel}) {
        InputEvent e = event(type);
        CHECK(input::yieldToOwner(e));
    }
    InputEvent press = event(InputType::MouseButton, kInputDown | kInputHasPosition);
    CHECK(input::yieldToOwner(press));
    InputEvent release = event(InputType::MouseButton, kInputHasPosition);
    CHECK(!input::yieldToOwner(release) && release.flags == 0);  // let go, without moving the pointer
    for (InputType type : {InputType::Key, InputType::Text, InputType::ReleaseAll}) {
        InputEvent e = event(type, kInputDown);
        CHECK(!input::yieldToOwner(e));
    }
    // only buttons are let go when the owner takes over
    std::vector<DWORD> sent;
    {
        input::InputInjector injector([&](INPUT* in, UINT n) {
            for (UINT i = 0; i < n; ++i) sent.push_back(in[i].type == INPUT_MOUSE ? in[i].mi.dwFlags : 0xFFFF0000);
        });
        InputEvent key = event(InputType::Key, kInputDown);
        key.scan = 30;
        injector.apply(key);
        injector.apply(event(InputType::MouseButton, kInputDown));
        sent.clear();
        injector.releaseButtons();
        CHECK(sent == std::vector<DWORD>{MOUSEEVENTF_LEFTUP} && !injector.buttonsHeld());
    }

    // the two colours keep the outline of any pointer: white takes the colour, black turns white
    const Bytes picture = {255, 255, 255, 255, 0, 0, 0, 255, 0, 0, 0, 0};
    const Bytes tinted = ui::tintPointer(picture, 0x2F7BFF);
    CHECK((tinted == Bytes{0xFF, 0x7B, 0x2F, 255, 255, 255, 255, 255, 255, 255, 255, 0}));
    CHECK(ui::tintPointer(picture, ui::kMyPointer, 0.5f)[3] == 128);

    // the island never leaves the screen
    const RECT screen{0, 0, 1920, 1040}, left{-1280, 0, 0, 1000};
    auto at = [](RECT r, LONG x, LONG y) { return r.left == x && r.top == y && r.right == x + 640 && r.bottom == y + 64; };
    CHECK(at(ui::keepInside({100, 200, 740, 264}, screen), 100, 200));
    CHECK(at(ui::keepInside({-300, -50, 340, 14}, screen), 0, 0));
    CHECK(at(ui::keepInside({1800, 1030, 2440, 1094}, screen), 1280, 976));
    CHECK(at(ui::keepInside({-200, 10, 440, 74}, left), -640, 10));
    // dragged: drawn to the edges when near, free elsewhere, never outside
    CHECK(ui::snapAxis(500, 100, 0, 1000, 32, 8) == 500);
    CHECK(ui::snapAxis(39, 100, 0, 1000, 32, 8) == 8 && ui::snapAxis(-900, 100, 0, 1000, 32, 8) == 8);
    CHECK(ui::snapAxis(41, 100, 0, 1000, 32, 8) == 41);
    CHECK(ui::snapAxis(861, 100, 0, 1000, 32, 8) == 892 && ui::snapAxis(5000, 100, 0, 1000, 32, 8) == 892);
    CHECK(ui::snapAxis(0, 2000, 0, 1000, 32, 8) == -500);  // too long for the area: centred
    CHECK(at(ui::snapInside({1260, 20, 1900, 84}, screen, 32, 8), 1272, 8));
    CHECK(at(ui::snapInside({600, 990, 1240, 1054}, screen, 32, 8), 600, 968));
    // another screen only when pushed well past the edge
    CHECK(!ui::pushedThrough({1919, 500}, screen, 80) && !ui::pushedThrough({1990, 500}, screen, 80));
    CHECK(ui::pushedThrough({2001, 500}, screen, 80) && ui::pushedThrough({-81, 500}, screen, 80));
}

// The decisions of the rate controller, with a made up clock: no network.
void testRateControl() {
    {  // an older viewer, which confirms nothing: the local queue and the reports of losses
        video::RateController rate;
        rate.setRange(600'000, 20'000'000);
        CHECK(rate.bitrate() == 15'000'000 && !rate.feedback());
        CHECK(rate.maySend(1000, 0) && !rate.maySend(1000, 8 * 1024 * 1024));
        CHECK(rate.update(1'000'000) && rate.bitrate() == 11'250'000);
        // pings far too slow: next to nothing is sent until they come back
        rate.sent(1, 1000, 2'000'000);
        rate.slowPing(2000);
        CHECK(!rate.maySend(2'100'000, 0) && rate.maySend(2'600'000, 0));
        rate.slowPing(0);
        CHECK(rate.maySend(2'100'000, 0));
    }
    video::RateController rate;
    rate.setRange(600'000, 20'000'000);
    uint64_t now = 10'000'000;
    rate.sent(1, 20'000, now);
    rate.received(1, now += 40'000);
    CHECK(rate.feedback() && rate.bitrate() == 10'000'000);  // from the middle
    // frames not confirmed: after a few the next one waits, however empty the local queue is
    uint32_t id = 1;
    size_t ahead = 0;
    while (rate.maySend(now, 0) && ahead < 10'000'000) {
        rate.sent(++id, 20'000, now);
        ahead += 20'000;
    }
    CHECK(ahead >= 20'000 && ahead <= 60'000);  // never more than a twentieth of a second or so
    rate.received(id, now += 40'000);
    CHECK(rate.maySend(now, 0));
    // frames that wait in queues bring the rate down
    const int before = rate.bitrate();
    for (int i = 0; i < 10; ++i) {
        rate.sent(++id, 20'000, now);
        rate.received(id, now += 300'000);
        rate.update(now);
    }
    CHECK(rate.bitrate() < before / 2 && rate.bitrate() >= 600'000);
    // and an open path lets it climb again, while it is being used
    const int low = rate.bitrate();
    for (int i = 0; i < 100; ++i) {
        const size_t bytes = static_cast<size_t>(rate.bitrate() / 8 / 60);
        for (int f = 0; f < 12; ++f) {
            rate.sent(++id, bytes, now);
            rate.received(id, now += 16'700);
            rate.update(now);
        }
    }
    CHECK(rate.bitrate() > low * 2 && rate.bitrate() <= 20'000'000);
    // a frame never confirmed does not stop the stream for ever
    for (int i = 0; i < 8; ++i) rate.sent(++id, 500'000, now);
    CHECK(!rate.maySend(now, 0) && rate.maySend(now + 4'000'000, 0));
}

// A window dragged on the other side, over narrow lines simulated on this computer: how late
// the picture and the ping get. Real connections, no capture and nothing shown.
void testCongestion() {
    if (!gNet) {
        std::printf("    skipped (run with --net; takes a few minutes of local traffic)\n");
        return;
    }
    struct Line {
        const char* name;
        netsim::Scenario s;
    };
    const Line lines[] = {{"10 Mbit/s, 40 ms, coda 1 MB", {10, 20, 1024}},
                          {"30 Mbit/s, 24 ms, coda 2 MB", {30, 12, 2048, true, true, 0, 30}},
                          {"4 Mbit/s, 80 ms, coda 512 kB", {4, 40, 512}},
                          {"20 Mbit/s, 60 ms, 120 fps", {20, 30, 1024, true, true, 0, 30, 120}},
                          {"10 Mbit/s, 40 ms, perdite 1%", {10, 20, 1024, true, true, 0, 20, 60, 10, 1.0}}};
    std::printf("    %-30s %-9s %7s %7s %8s %9s %6s %6s %6s %4s\n", "linea", "chi guarda", "mediana", "p95",
                "peggiore", "ping p95", "fps", "Mbit/s", "tardi", "key");
    // as 1.11.0, as an older viewer with this host, and with both up to date
    const std::tuple<const char*, bool, bool> variants[] = {
        {"1.11.0", false, false}, {"vecchio", false, true}, {"nuovo", true, true}};
    for (const Line& line : lines) {
        for (const auto& [name, feedback, hints] : variants) {
            netsim::Scenario s = line.s;
            s.feedback = feedback;
            s.pingHints = hints;
            const netsim::Result r = netsim::run(s);
            REQUIRE(r.connected);
            std::printf("    %-30s %-9s %6.0fms %5.0fms %6.0fms %7.0fms %6.1f %6.1f %5.1f%% %4d\n", line.name,
                        name, r.medianMs, r.p95Ms, r.worstMs, r.pingP95Ms, r.fps, r.mbps,
                        r.lateShare * 100, r.keyRequests);
            std::fflush(stdout);
            if (feedback) {  // what both up to date must do
                const bool lossy = line.s.lossPercent > 0;
                CHECK(r.p95Ms < 300 && r.lateShare < 0.03);
                CHECK(lossy || (r.mbps > std::min<double>(line.s.mbps, line.s.maxMbps) * 0.65 && r.fps > 40));
                CHECK(lossy || r.pingP95Ms < 400);
            }
        }
    }
}

// How a session begins on a narrow line: the picture moves from the start and the first key frame
// is a large one. When it is there, how late what follows is, and how many key frames it took.
void testFirstPicture() {
    if (!gNet) {
        std::printf("    skipped (run with --net; takes a few minutes of local traffic)\n");
        return;
    }
    struct Line {
        const char* name;
        double mbps;
        int delayMs;
        double loss;
    };
    const Line lines[] = {{"50 Mbit/s, 4 ms", 50, 2, 0},
                          {"8 Mbit/s, 60 ms, perdite 2%", 8, 30, 2},
                          {"3 Mbit/s, 60 ms", 3, 30, 0},
                          {"1,5 Mbit/s, 80 ms", 1.5, 40, 0}};
    std::printf("    %-30s %9s %8s %8s %6s %9s %7s\n", "linea", "prima", "mediana", "p95", "fps", "richieste", "chiave");
    for (const Line& line : lines) {
        netsim::Scenario s;
        s.mbps = line.mbps;
        s.delayMs = line.delayMs;
        s.lossPercent = line.loss;
        s.quietSeconds = 0;
        s.keyKb = 250;
        const netsim::Result r = netsim::run(s);
        REQUIRE(r.connected);
        std::printf("    %-30s %7.0fms %6.0fms %6.0fms %6.1f %9d %7d\n", line.name, r.firstPictureMs, r.medianMs,
                    r.p95Ms, r.fps, r.keyRequests, r.keyFrames);
        std::fflush(stdout);
        CHECK(r.firstPictureMs >= 0);
    }
}

// The pointer the controlled computer wears. The one of this computer is changed only with
// --pointer, for a moment.
void testPointer() {
    // who has it: the owner while they hold it, else whoever used it last; bright while moving
    auto use = [](uint64_t now, uint64_t owner, uint64_t viewer, bool isViewer, bool moving) {
        const ui::PointerUse u = ui::pointerUse(now, owner, viewer);
        return u.viewer == isViewer && u.moving == moving;
    };
    CHECK(use(10000, 0, 0, false, false));
    CHECK(use(10000, 9000, 0, false, true) && use(10000, 9000, 9500, false, true));
    CHECK(use(11001, 9000, 0, false, false));
    CHECK(use(10000, 0, 9000, true, true) && use(12000, 0, 9000, true, false));
    CHECK(use(20000, 15000, 17000, true, false) && use(20000, 17000, 15000, false, false));

    // FeliDesk's arrow: the tip on the hot spot, filled and edged
    const video::CursorState arrow = ui::arrowShape(ui::kMyPointer, 0xFFFFFF, 32);
    auto pixel = [](const video::CursorState& s, int x, int y) {
        const uint8_t* p = &s.pixels[(static_cast<size_t>(y) * s.width + x) * 4];
        return std::array<int, 4>{p[2], p[1], p[0], p[3]};  // red, green, blue, alpha
    };
    CHECK(arrow.width == 32 && arrow.height == 32 && arrow.pixels.size() == 32 * 32 * 4);
    CHECK(arrow.hotX == arrow.hotY && arrow.hotX >= 1 && arrow.hotX <= 2);
    CHECK(pixel(arrow, arrow.hotX, arrow.hotY)[3] > 100);
    CHECK((pixel(arrow, 4, 8) == std::array<int, 4>{0x2F, 0x7B, 0xFF, 255}));
    const auto edge = pixel(arrow, 0, 10);
    CHECK(edge[0] == 255 && edge[1] == 255 && edge[2] == 255 && edge[3] > 150);
    CHECK(pixel(arrow, 28, 4)[3] == 0 && pixel(arrow, 30, 30)[3] == 0);
    // smaller than the arrow of Windows: nothing below the 19th row or beyond the 15th column
    bool compact = true;
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) compact = compact && ((x < 15 && y < 19) || pixel(arrow, x, y)[3] == 0);
    CHECK(compact);
    // what the viewer gets, once coloured there, is that same arrow
    const video::CursorState neutral = ui::arrowShape(0xFFFFFF, 0x000000, 32);
    video::CursorState seen = neutral;
    seen.pixels = ui::tintPointer(neutral.pixels, ui::kMyPointer);
    CHECK(pixel(seen, 4, 8) == pixel(arrow, 4, 8) && pixel(seen, 0, 10) == pixel(arrow, 0, 10));
    CHECK(ui::arrowShape(0, 0, 4096).width == 256 && ui::arrowShape(0, 0, 1).width == 16);

    // other pointers: light takes the colour and the dark edge stays...
    video::CursorState two;
    two.width = 2;
    two.height = 1;
    two.pixels = {255, 255, 255, 255, 0, 0, 0, 255};
    CHECK((ui::colouredShape(two, 0xFF8A4C).pixels == Bytes{0x4C, 0x8A, 0xFF, 255, 0, 0, 0, 255}));
    // ... and an all dark one, as the text pointer, is coloured and edged in white
    video::CursorState bar;
    bar.width = bar.height = 3;
    bar.pixels.assign(36, 0);
    bar.pixels[19] = 255;  // the middle one
    const video::CursorState coloured = ui::colouredShape(bar, 0xFF8A4C);
    CHECK((pixel(coloured, 1, 1) == std::array<int, 4>{0xFF, 0x8A, 0x4C, 255}));
    CHECK((pixel(coloured, 0, 0) == std::array<int, 4>{255, 255, 255, 255}));

    // a Windows cursor made from the picture says the same things back
    const HCURSOR made = ui::makeCursor(arrow);
    REQUIRE(made != nullptr);
    video::CursorState back;
    CHECK(video::readCursor(made, back));
    CHECK(back.width == 32 && back.hotX == arrow.hotX && back.hotY == arrow.hotY);
    const auto inside = pixel(back, 4, 8);
    CHECK(std::abs(inside[0] - 0x2F) <= 2 && std::abs(inside[1] - 0x7B) <= 2 && inside[2] >= 253);
    DestroyCursor(made);

    // while a pointer is dressed, whoever watches gets its stand-in (nothing changes here)
    CURSORINFO now{sizeof now};
    if (GetCursorInfo(&now) && now.hCursor) {
        video::MonitorInfo everywhere{};
        everywhere.rect = {-100000, -100000, 100000, 100000};
        video::CursorWatcher watcher;
        video::CursorState watched;
        watcher.poll(everywhere, watched);
        video::setCursorStandIns({{now.hCursor, two}});
        CHECK(watcher.poll(everywhere, watched) && watched.pixels == two.pixels && watched.width == 2);
        const uint64_t serial = watched.shapeSerial;
        video::setCursorStandIns({{now.hCursor, two}});  // only brighter: nothing to send again
        watcher.poll(everywhere, watched);
        CHECK(watched.shapeSerial == serial);
        video::setCursorStandIns({});
        watcher.poll(everywhere, watched);
        CHECK(watched.shapeSerial != serial);
    }

    ui::SystemPointer untouched;
    CHECK(!untouched.wear(ui::kMyPointer, true) && !untouched.worn());

    if (!gPointer) {
        std::printf("    skipped (run with --pointer; the mouse pointer turns blue and orange for a moment)\n");
        return;
    }
    const HCURSOR system = LoadCursorW(nullptr, IDC_ARROW);
    video::CursorState before, worn, after;
    REQUIRE(video::readCursor(system, before));
    const fs::path marker = tempRoot() / L"pointer.changed";
    ui::SystemPointer pointer;
    pointer.enable(marker);
    CHECK(pointer.wear(ui::kMyPointer, true));
    CHECK(fs::exists(marker));
    CHECK(LoadCursorW(nullptr, IDC_ARROW) == system);  // the same handle, another picture
    CHECK(video::readCursor(system, worn) && worn.pixels != before.pixels);
    Sleep(600);
    CHECK(pointer.wear(ui::kOwnerPointer, false));
    Sleep(600);
    pointer.takeOff();
    CHECK(!fs::exists(marker) && !pointer.worn());
    CHECK(video::readCursor(system, after) && after.pixels == before.pixels);
    // left changed by a run that ended badly: put back at the next start
    {
        ui::SystemPointer broken;
        broken.enable(marker);
        CHECK(broken.wear(ui::kMyPointer, true));
    }
    ui::SystemPointer next;
    next.enable(marker);
    CHECK(!fs::exists(marker));
    CHECK(video::readCursor(system, after) && after.pixels == before.pixels);
    video::setCursorStandIns({});
}

// The viewer is told where the owner's pointer is and when they are using the mouse. Nothing
// is injected: the owner's movements are fed to the program directly.
void testOwnerSession() {
    auto pair = Pair::create(L"owner");
    REQUIRE(pair->online());
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    Permissions control{};
    control.view = control.control = true;
    control.audio = control.files = control.clipboard = control.shared = false;
    pair->host->hostSession()->approve(control, false);
    REQUIRE(waitState(v, ViewerState::Active));
    CHECK(waitFor([&] { return v->owner().known; }, 5000));
    POINT here{};
    GetCursorPos(&here);
    auto host = pair->host->hostSession();
    REQUIRE(host != nullptr);
    CHECK(!host->viewerPointer());
    CHECK(host->controlling() && host->viewerUsedAt() == 0);
    // the real pipeline paces itself on the frames this viewer confirms
    CHECK(waitFor([&] { return host->confirmedFrame() >= 3; }, 8000));
    // each calls the other by the name their computer gives itself, or by the one given here
    CHECK(v->remoteName() == "Host di prova" && host->remoteName() == "Viewer di prova");
    pair->host->config().upsertDevice({pair->viewer->myId(), "Viewer di prova", "Marco", "", false, 0});
    CHECK(host->remoteName() == "Marco" && host->ownName() == "Host di prova");
    input::ownerMouse().event(false, WM_LBUTTONDOWN, here, steadyMs());
    CHECK(waitFor([&] { return v->owner().active; }, 2000));
    const uint64_t since = steadyMs();
    {
        // aimed where the pointer already is, in case it were let through
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
        const RECT& m = mi.rcMonitor;
        if (PtInRect(&m, here)) {
            InputEvent move{};
            move.type = static_cast<uint8_t>(InputType::MouseMove);
            move.x = static_cast<uint16_t>(MulDiv(here.x - m.left, 65535, m.right - m.left - 1));
            move.y = static_cast<uint16_t>(MulDiv(here.y - m.top, 65535, m.bottom - m.top - 1));
            v->sendInput(move);
            CHECK(waitFor([&] { return host->viewerPointer().has_value(); }, 1000));
            const auto at = host->viewerPointer();
            CHECK(at && std::abs(at->x - here.x) <= 2 && std::abs(at->y - here.y) <= 2);
            CHECK(host->viewerUsedAt() == 0);  // held back: the pointer stays the owner's
        }
    }
    LASTINPUTINFO before{sizeof before, 0}, after{sizeof after, 0};
    GetLastInputInfo(&before);
    const bool freed = waitFor([&] { return !v->owner().active; }, 4000);
    const uint64_t held = steadyMs() - since;
    GetLastInputInfo(&after);
    // as in the views: this computer's real mouse counts too
    if (before.dwTime == after.dwTime) {
        std::printf("    free again after %llu ms\n", static_cast<unsigned long long>(held));
        CHECK(freed);
        CHECK(held > 1700 && held < 2600);
    } else {
        std::printf("    skipped: this computer was in use, the mouse could not rest\n");
    }
    v->disconnect();
}

// The island and the two pointers, drawn for a look.
void testOwnerViews() {
    if (!gViews) {
        std::printf("    skipped (run with --views)\n");
        return;
    }
    auto pair = Pair::create(L"owner-views");
    REQUIRE(pair->online());
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    Permissions look{};
    look.view = true;
    look.control = look.audio = look.files = look.clipboard = look.shared = false;
    pair->host->hostSession()->approve(look, false);
    REQUIRE(waitState(v, ViewerState::Active));
    auto host = pair->host->hostSession();
    ui::GfxCore::get();
    auto pump = [](unsigned ms) {
        const uint64_t end = steadyMs() + ms;
        while (steadyMs() < end) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            Sleep(10);
        }
    };
    auto shot = [&](HWND window, const wchar_t* name) {
        CHECK(saveWindow(window, tempRoot() / name));
        std::printf("    view: %s\n", pathUtf8(tempRoot() / name).c_str());
    };
    {
        // with --screen the island shows here for a few seconds, to try what keeps it inside
        ui::IndicatorWindow island(host);
        if (!gScreen) island.unconfined();
        island.open();
        pump(600);
        shot(island.hwnd(), L"island.png");
        const float scale = GetDpiForWindow(island.hwnd()) / 96.0f;
        auto click = [&](float x, float y) {
            const LPARAM at = MAKELPARAM(static_cast<int>(x * scale), static_cast<int>(y * scale));
            for (auto [message, wParam] : {std::pair<UINT, WPARAM>{WM_MOUSEMOVE, 0},
                                           {WM_LBUTTONDOWN, MK_LBUTTON},
                                           {WM_LBUTTONUP, 0}}) {
                PostMessageW(island.hwnd(), message, wParam, at);
                pump(80);
            }
            pump(400);
        };
        auto size = [&] {
            RECT r{};
            GetWindowRect(island.hwnd(), &r);
            return r;
        };
        auto inside = [&] {
            const RECT r = size();
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
            return r.left >= mi.rcWork.left && r.top >= mi.rcWork.top && r.right <= mi.rcWork.right &&
                   r.bottom <= mi.rcWork.bottom;
        };
        // the six dots, as with the pointer over a free part; painted before the message that
        // says the pointer left (the real one is elsewhere) is read
        auto hovered = [&](float x, float y, const wchar_t* name) {
            SendMessageW(island.hwnd(), WM_MOUSEMOVE, 0,
                         MAKELPARAM(static_cast<int>(x * scale), static_cast<int>(y * scale)));
            UpdateWindow(island.hwnd());
            Sleep(150);
            shot(island.hwnd(), name);
            pump(100);
        };
        // the permissions: the shield, then the tabs and the grid below the bar
        {
            auto granted = [&] { return host->snapshot().permissions; };
            auto settle = [&](const Permissions& wanted) {
                for (int i = 0; i < 30 && !(granted() == wanted); ++i) pump(100);
                island.refresh();
                pump(300);
                return granted() == wanted;
            };
            const Permissions before = granted();
            click(324, 30);  // the shield
            CHECK(size().bottom - size().top > 280 * scale);
            shot(island.hwnd(), L"island-perms.png");
            // while the other side only watches, what is clicked here is the owner's
            REQUIRE(!granted().control);
            click(480, 222);  // "Tutti i file", the last tile
            Permissions own = before;
            own.files = true;
            CHECK(settle(own));
            shot(island.hwnd(), L"island-perms-custom.png");
            click(210, 90);  // "Solo guardare", then back to the owner's own
            CHECK(settle(ui::presetPermissions(ui::PermissionPreset::View)));
            click(500, 90);  // "Personalizzato"
            CHECK(settle(own));
            click(50, 90);  // "Completo", the first tab
            const Permissions full = ui::presetPermissions(ui::PermissionPreset::Full);
            CHECK(settle(full));
            shot(island.hwnd(), L"island-perms-full.png");
            // with the control granted, a simulated click counts as the other side's: refused
            click(480, 222);
            pump(500);
            CHECK(granted() == full);
            host->setPermissions(before);
            CHECK(settle(before));
            click(324, 30);  // closed again
            CHECK(size().bottom - size().top < 80 * scale);
        }
        hovered(200, 32, L"island-hover.png");
        // "collapse": left of the Disconnect button
        for (float x = 438; x > 398 && size().right - size().left > 300 * scale; x -= 12) click(x, 30);
        CHECK(host->snapshot().state == HostState::Active);  // it was not the Disconnect button
        CHECK(size().right - size().left < 200 * scale);
        pump(200);
        shot(island.hwnd(), L"island-pill.png");
        hovered(82, 20, L"island-pill-hover.png");
        if (gScreen) {
        for (POINT away : {POINT{-30000, -30000}, POINT{30000, 30000}, POINT{-40, 500}}) {
            SetWindowPos(island.hwnd(), nullptr, away.x, away.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            pump(100);
            CHECK(inside());
        }
        // every screen can take it
        std::vector<RECT> screens;
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR, HDC, LPRECT r, LPARAM list) -> BOOL {
                reinterpret_cast<std::vector<RECT>*>(list)->push_back(*r);
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&screens));
        std::printf("    screens: %zu\n", screens.size());
        for (const RECT& screen : screens) {
            SetWindowPos(island.hwnd(), nullptr, screen.left + 200, screen.top + 200, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            pump(150);
            const RECT r = size();
            CHECK(r.left >= screen.left && r.right <= screen.right && r.top >= screen.top && inside());
        }
        // against the bottom edge, it stays there when it grows again
        SetWindowPos(island.hwnd(), nullptr, 600, 30000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        pump(150);
        }
        // the button of the pill opens it again, also near the edge
        const RECT reduced = size();
        click((reduced.right - reduced.left) / scale - 22, 20);
        CHECK(size().right - size().left > 500 * scale && (!gScreen || inside()));
        // the two marks the owner sees: left out of the picture sent, and the mouse goes through
        ui::PointerMark guest(ui::kMyPointer), mine(ui::kOwnerPointer, false);
        guest.place({-4000, 300}, L"PC di Marco", false);
        mine.place({-4000, 400}, L"Il mio computer", false);
        pump(300);
        DWORD affinity = 0;
        CHECK(GetWindowDisplayAffinity(guest.hwnd(), &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE);
        const auto style = GetWindowLongPtrW(guest.hwnd(), GWL_EXSTYLE);
        CHECK((style & WS_EX_TRANSPARENT) && (style & WS_EX_LAYERED) && (style & WS_EX_NOACTIVATE));
        shot(mine.hwnd(), L"mark.png");
        guest.conceal();
        CHECK(!guest.visible());
        island.destroy();
    }
    // the window of whoever controls, with the owner's pointer
    host->setPermissions({true, true, false, false, false, false});
    CHECK(waitFor([&] { return v->owner().known && v->snapshot().permissions.control; }, 5000));
    ui::SessionWindow window(v);
    ui::WindowOptions o;
    o.width = 1000;
    o.height = 640;
    o.toolWindow = true;
    o.noActivate = true;
    REQUIRE(window.create(o));
    SetWindowPos(window.hwnd(), nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    window.show(false);
    auto refresh = [&](unsigned ms) {
        for (unsigned i = 0; i < ms / 100; ++i) {
            window.refresh();
            pump(100);
        }
    };
    refresh(1500);
    // the toolbar is dragged by any free part and snaps to the edges (only watching: nothing
    // posted here reaches the other computer)
    host->setPermissions({true, false, false, false, false, false});
    CHECK(waitFor([&] { return !v->snapshot().permissions.control; }, 3000));
    refresh(500);
    {
        const float k = GetDpiForWindow(window.hwnd()) / 96.0f;
        RECT client{};
        GetClientRect(window.hwnd(), &client);
        const float w = client.right / k, h = client.bottom / k;
        auto send = [&](UINT message, float x, float y) {
            PostMessageW(window.hwnd(), message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON,
                         MAKELPARAM(static_cast<int>(x * k), static_cast<int>(y * k)));
            pump(120);
        };
        auto drag = [&](float fromX, float fromY, float toX, float toY) {
            send(WM_LBUTTONDOWN, fromX, fromY);
            send(WM_MOUSEMOVE, (fromX + toX) / 2, (fromY + toY) / 2);
            send(WM_MOUSEMOVE, toX, toY);
            send(WM_LBUTTONUP, toX, toY);
            refresh(200);
        };
        ui::Rect bar = window.toolbarRect();
        CHECK(std::abs(bar.y - 10) < 1 && std::abs(bar.cx() - w / 2) < 2);
        drag(bar.x + 12, bar.cy(), w - 3, h - 3);
        bar = window.toolbarRect();
        CHECK(std::abs(bar.right() - (w - 10)) < 1 && std::abs(bar.bottom() - (h - 10)) < 1);
        shot(window.hwnd(), L"bar-corner.png");
        drag(bar.x + 12, bar.cy(), -500, 300);
        bar = window.toolbarRect();
        CHECK(std::abs(bar.x - 10) < 1 && bar.y > 200 && bar.bottom() < h);
        // folded: the button, then the pill is dragged without opening, then pressed to open
        send(WM_LBUTTONDOWN, bar.right() - 86, bar.cy());
        send(WM_LBUTTONUP, bar.right() - 86, bar.cy());
        refresh(200);
        ui::Rect pill = window.toolbarRect();
        CHECK(pill.w < 120);
        // a short drag, ending over the pill as with a real mouse, must not open it
        drag(pill.cx(), pill.cy(), pill.cx() + 90, pill.cy() + 60);
        CHECK(window.toolbarRect().w < 120 && std::abs(window.toolbarRect().cx() - (pill.cx() + 90)) < 2);
        pill = window.toolbarRect();
        drag(pill.cx(), pill.cy(), w - 3, 3);
        pill = window.toolbarRect();
        CHECK(pill.w < 120 && std::abs(pill.right() - (w - 10)) < 1 && std::abs(pill.y - 10) < 1);
        send(WM_LBUTTONDOWN, pill.cx(), pill.cy());
        send(WM_LBUTTONUP, pill.cx(), pill.cy());
        refresh(200);
        CHECK(window.toolbarRect().w > 500);
    }
    host->setPermissions({true, true, false, false, false, false});
    CHECK(waitFor([&] { return v->owner().known && v->snapshot().permissions.control; }, 5000));
    refresh(500);
    // a place in the middle of the shown screen, as if the owner had moved there
    const POINT middle{900, 500};
    input::ownerMouse().event(false, WM_LBUTTONDOWN, middle, steadyMs());
    CHECK(waitFor([&] { return v->owner().active; }, 2000));
    refresh(500);
    shot(window.hwnd(), L"owner-active.png");
    LASTINPUTINFO before{sizeof before, 0}, after{sizeof after, 0};
    GetLastInputInfo(&before);
    refresh(2300);
    GetLastInputInfo(&after);
    // the hook of this computer sees its real mouse too: resting can only be told if nobody
    // touched it meanwhile
    if (before.dwTime == after.dwTime)
        CHECK(!v->owner().active);
    else
        std::printf("    skipped: this computer was in use, the mouse could not rest\n");
    shot(window.hwnd(), L"owner-resting.png");
    window.detach();
    window.destroy();
    v->disconnect();
}

void testPerformance() {
    if (!gPerfSeconds) {
        std::printf("    skipped (run with --perf SECONDS)\n");
        return;
    }
    auto pair = Pair::create(L"perf");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });
    Animation animation(1920, 1080);
    auto processCpuMs = [] {
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        auto v = [](FILETIME f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        return (v(k) + v(u)) / 10000;
    };
    // baseline: the animation itself
    const uint64_t b0 = processCpuMs(), t0 = steadyMs();
    Sleep(3000);
    const double baseline = (processCpuMs() - b0) * 100.0 / (steadyMs() - t0);
    for (const int height : {1080, 0}) {
        auto v = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
        REQUIRE(v != nullptr);
        REQUIRE(waitState(v, ViewerState::Active));
        StreamPreferences prefs = v->snapshot().preferences;
        prefs.maxHeight = height;
        prefs.quality = Quality::Auto;
        v->setPreferences(prefs);
        Sleep(4000);
        const uint64_t c0 = processCpuMs(), s0 = steadyMs();
        double fps = 0, kbps = 0, latency = 0, decode = 0, encode = 0, rtt = 0, worst = 1e9;
        int samples = 0;
        for (int i = 0; i < gPerfSeconds; ++i) {
            Sleep(1000);
            const auto s = v->receiver().stats();
            auto h = pair->host->hostSession();
            if (!h) break;
            const auto hs = h->snapshot().video;
            fps += s.fps;
            kbps += s.kbps;
            latency += s.latencyMs;
            decode += s.decodeMs;
            encode += hs.encodeMs;
            rtt += v->roundTripMs();
            worst = std::min(worst, s.fps);
            ++samples;
        }
        const double cpu = (processCpuMs() - c0) * 100.0 / (steadyMs() - s0);
        PROCESS_MEMORY_COUNTERS_EX mem{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof mem);
        const auto s = v->receiver().stats();
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        REQUIRE(samples > 0);
        std::printf(
            "    PERF %dx%d: fps avg %.1f (min %.1f), %.1f Mbit/s, capture->decoded %.1f ms, encode %.2f ms, decode "
            "%.2f ms, rtt %.0f ms\n    PERF CPU host+viewer %.1f%% of one core (animation baseline %.1f%%; %lu "
            "logical CPUs), private memory %.0f MiB, frames lost %llu\n",
            s.width, s.height, fps / samples, worst, kbps / samples / 1000, latency / samples, encode / samples,
            decode / samples, rtt / samples, cpu, baseline, si.dwNumberOfProcessors,
            mem.PrivateUsage / 1048576.0, static_cast<unsigned long long>(s.framesLost));
        CHECK(fps / samples > 45);
        v->disconnect();
        REQUIRE(waitNoHost(*pair->host));
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc == 2 && std::wstring(argv[1]) == L"--tone") {  // the second program of the mixer test
        FaintTone tone;
        Sleep(60000);
        return 0;
    }
    SetConsoleOutputCP(CP_UTF8);
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--input") gInput = true;
        else if (a == L"--stun") gStun = true;
        else if (a == L"--views") gViews = true;
        else if (a == L"--sound") gSound = true;
        else if (a == L"--screen") gScreen = true;
        else if (a == L"--pointer") gPointer = true;
        else if (a == L"--net") gNet = true;
        else if (a == L"--quiet") gQuiet = true;
        else if (a == L"--perf" && i + 1 < argc) gPerfSeconds = _wtoi(argv[++i]);
        else if (a == L"--filter" && i + 1 < argc) filter = narrow(argv[++i]);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the output if a run is cut short
    logInit(tempRoot() / L"tests.log");
    const std::pair<const char*, void (*)()> tests[] = {
        {"crypto", testCrypto},
        {"pake", testPake},
        {"envelope", testEnvelope},
        {"paths-urls", testPaths},
        {"config", testConfig},
        {"input-mapping", testInputMapping},
        {"keyboard", testKeyboard},
        {"updates", testUpdates},
        {"hostile-input", testHostileInput},
        {"audit", testAudit},
        {"png", testImage},
        {"video-codec", testCodec},
        {"key-spacing", testKeySpacing},
        {"latency-chain", testLatencyChain},
        {"present-latency", testPresentLatency},
        {"change-to-send", testChangeToSend},
        {"audio", testAudio},
        {"app-audio", testAppAudio},
        {"mixer-sound", testMixerSound},
        {"mixer-session", testMixerSession},
        {"audio-view", testAudioView},
        {"logo-view", testLogoView},
        {"clipboard", testClipboard},
        {"fallback-gdi-software", testFallbackPipeline},
        {"stun-public", testStun},
        {"server-key", testServerKey},
        {"session-approval", testSessionApproval},
        {"session-code-data", testSessionCodeAndData},
        {"session-unattended-limits", testUnattendedAndLimits},
        {"session-relay", testRelay},
        {"input-live", testInputLive},
        {"backdrop", testBackdrop},
        {"remote-policy", testRemotePolicy},
        {"rate-control", testRateControl},
        {"congestion", testCongestion},
        {"first-picture", testFirstPicture},
        {"owner-mouse", testOwnerMouse},
        {"owner-session", testOwnerSession},
        {"owner-views", testOwnerViews},
        {"pointer", testPointer},
        {"news", testNews},
        {"shortcuts", testShortcuts},
        {"remote-window", testRemoteWindow},
        {"remote-control-session", testRemoteControlSession},
        {"share-and-chat", testSharedFolderAndChat},
        {"chat-view", testChatView},
        {"performance", testPerformance},
    };
    int run = 0;
    for (const auto& [name, fn] : tests) {
        if (!filter.empty() && std::string(name).find(filter) == std::string::npos) continue;
        std::printf("[ RUN  ] %s\n", name);
        std::fflush(stdout);
        const int before = gFailures;
        const uint64_t start = steadyMs();
        try {
            fn();
        } catch (const std::exception& e) {
            ++gFailures;
            std::printf("    FAILED with exception: %s\n", e.what());
        }
        std::printf("[ %s ] %s (%.1f s)\n", gFailures == before ? " OK " : "FAIL", name,
                    (steadyMs() - start) / 1000.0);
        std::fflush(stdout);
        ++run;
    }
    std::printf("\n%d tests, %d checks, %d failures\nlog: %s\n", run, gChecks, gFailures,
                pathUtf8(tempRoot() / L"tests.log").c_str());
    CoUninitialize();
    return gFailures ? 1 : 0;
}
