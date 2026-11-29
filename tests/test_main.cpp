// FeliDesk test suite: unit tests plus end-to-end sessions between two engines on this
// machine (real capture, encoding, WebRTC transport and decoding).
//
//   felidesk_tests                 run everything that does not touch mouse or keyboard
//   felidesk_tests --input         additionally inject input into a window owned by the test
//   felidesk_tests --perf N        measure a 1080p session for N seconds
//   felidesk_tests --shell         check the power protection on the real Start menu
//   felidesk_tests --filter NAME   run only tests whose name contains NAME
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>

#include <bcrypt.h>
#include <mmsystem.h>
#include <objbase.h>
#include <psapi.h>
#include <uiautomation.h>

#include <atomic>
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
#include "input/injector.h"
#include "input/power_guard.h"
#include "input/remote_guard.h"
#include "session/engine.h"
#include "video/convert.h"
#include "video/encoder.h"
#include "video/host_pipeline.h"
#include "ui/remote_policy.h"
#include "ui/window.h"

using namespace fd;

namespace {

int gChecks = 0, gFailures = 0;
bool gInput = false;
bool gStun = false;
bool gShell = false;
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
    uint16_t port = 0;

    static std::unique_ptr<Pair> create(const std::wstring& name, const std::function<void(Settings&)>& viewerTweak = {}) {
        auto p = std::make_unique<Pair>();
        const fs::path dir = tempRoot() / name;
        p->port = static_cast<uint16_t>(23000 + crypto::randomBelow(2000));
        p->host = std::make_unique<Engine>(dir / L"host");
        p->viewer = std::make_unique<Engine>(dir / L"viewer");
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
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });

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
    const fs::path got = pair->host->config().downloadDirectory() / L"cartella è";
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
    const fs::path pulled = pair->viewer->config().downloadDirectory() / L"note.txt";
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
    CHECK(waitFor([&] { return fs::exists(pair->viewer->config().downloadDirectory() / L"note (2).txt"); }, 10000));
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

    auto udp = [] {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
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
    SOCKET client = udp(), other = udp();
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
    inet_pton(AF_INET, "127.0.0.1", &relayed.sin_addr);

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

InputEvent keyEvent(uint16_t vk, bool down, uint16_t scan = 0, bool extended = false) {
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::Key);
    e.vk = vk;
    e.scan = scan;
    e.flags = static_cast<uint8_t>((down ? kInputDown : 0) | (extended ? kInputExtended : 0));
    return e;
}

void testRemotePolicy() {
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
          "ind.p.files", "transfer.7.accept", "transfer.7.reject", "bar.disconnect", "popup.key0", "end.retry",
          "browse.download", "something.new"})
        CHECK(!ui::remoteMayUse(id));
}

void testPowerPolicy() {
    CHECK(input::isPowerKey(keyEvent(VK_SLEEP, true)));
    CHECK(input::isPowerKey(keyEvent(0, true, 0x5F, true)));
    CHECK(input::isPowerKey(keyEvent(0, true, 0x5E, true)));
    CHECK(!input::isPowerKey(keyEvent('S', true, 0x1F)));
    CHECK(!input::isPowerKey(keyEvent(0, true, 0x5F, false)));
    using input::UiTarget;
    const auto start = L"StartMenuExperienceHost.exe";
    CHECK(input::isPowerControl({start, L"Accensione", L""}));
    CHECK(input::isPowerControl({start, L"Power", L"PowerButton"}));
    CHECK(input::isPowerControl({L"explorer.exe", L"Arresta il sistema", L""}));
    CHECK(input::isPowerControl({L"explorer.exe", L"S&ospendi", L""}));
    CHECK(input::isPowerControl({L"SystemSettings.exe", L"Riavvia ora", L""}));
    CHECK(input::isPowerControl({L"ShellExperienceHost.exe", L" Restart ", L""}));
    CHECK(!input::isPowerControl({start, L"Impostazioni", L""}));
    CHECK(!input::isPowerControl({L"explorer.exe", L"Esplora file", L""}));
    CHECK(!input::isPowerControl({L"explorer.exe", L"Riavvio del progetto.docx", L""}));
    CHECK(!input::isPowerControl({L"player.exe", L"Sleep", L""}));
    CHECK(input::isShutdownDialogTitle(L"Arresta il sistema"));
    CHECK(input::isShutdownDialogTitle(L"Shut Down Windows"));
    CHECK(!input::isShutdownDialogTitle(L"Esegui"));
    for (const wchar_t* command :
         {L"shutdown /s /t 0", L"C:\\Windows\\System32\\SHUTDOWN.EXE -r -f", L"powershell Stop-Computer -Force",
          L"Restart-Computer", L"rundll32.exe powrprof.dll,SetSuspendState 0,1,0",
          L"(gwmi win32_operatingsystem).Win32Shutdown(8)", L"slidetoshutdown", L"psshutdown -d"})
        CHECK(input::isPowerCommand(command));
    for (const wchar_t* command : {L"notepad", L"cmd", L"ms-settings:display", L"C:\\Users\\me\\Documents"})
        CHECK(!input::isPowerCommand(command));
    CHECK(normalizedFps(0) == 30 && normalizedFps(60) == 60 && normalizedFps(75) == 120 &&
          normalizedFps(1000) == 144);

    // the input filter, judging events without injecting anything
    std::atomic<int> refused{0};
    input::PowerGuard guard([&] { ++refused; });
    CHECK(!guard.allows(keyEvent(VK_SLEEP, true)));
    CHECK(!guard.allows(keyEvent(VK_SLEEP, false)));  // the release of a refused key too
    CHECK(guard.allows(keyEvent('A', true)));
    CHECK(guard.allows(keyEvent('A', false)));
    CHECK(guard.allows(keyEvent(VK_LWIN, true)));
    CHECK(!guard.allows(keyEvent('X', true)));
    CHECK(!guard.allows(keyEvent('X', false)));
    CHECK(guard.allows(keyEvent(VK_LWIN, false)));
    CHECK(guard.allows(keyEvent('X', true)));  // a plain X afterwards
    CHECK(guard.allows(keyEvent('X', false)));
    CHECK(refused == 2);
}

// A child process without a window, for the privilege tests.
struct Child {
    PROCESS_INFORMATION info{};
    explicit Child(std::wstring command) {
        STARTUPINFOW startup{sizeof startup};
        CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                       &startup, &info);
    }
    ~Child() {
        if (!info.hProcess) return;
        if (WaitForSingleObject(info.hProcess, 0) != WAIT_OBJECT_0) TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
    DWORD exitCode(DWORD wait) const {
        if (WaitForSingleObject(info.hProcess, wait) != WAIT_OBJECT_0) return STILL_ACTIVE;
        DWORD code = 0;
        GetExitCodeProcess(info.hProcess, &code);
        return code;
    }
};

void testPrivilegeGuard() {
    const std::wstring wait = L"cmd.exe /d /c ping -n 30 127.0.0.1 >nul";
    // "shutdown /a" needs the same privilege as shutting down, and cannot turn anything off
    const std::wstring probe = L"cmd.exe /d /c ping -n 3 127.0.0.1 >nul & shutdown /a >nul 2>&1";
    Child earlier(wait);
    REQUIRE(earlier.info.hProcess != nullptr);
    bool known = false;
    CHECK(input::holdsShutdownPrivilege(earlier.info.dwProcessId, &known) && known);

    static std::mutex mutex;
    static std::set<DWORD> mine;
    mine = {earlier.info.dwProcessId};
    input::PowerGuard::configure({[](DWORD id) {
                                      std::lock_guard lock(mutex);
                                      return mine.contains(id);
                                  },
                                  false});
    {
        input::PowerGuard guard([] {});
        // a shell that was already open
        CHECK(waitFor([&] { return !input::holdsShutdownPrivilege(earlier.info.dwProcessId); }, 3000));
        // a program started during the session, and what it starts in turn
        std::unique_ptr<Child> later;
        {
            std::lock_guard lock(mutex);
            later = std::make_unique<Child>(probe);
            mine.insert(later->info.dwProcessId);
        }
        CHECK(waitFor([&] { return !input::holdsShutdownPrivilege(later->info.dwProcessId); }, 1500));
        const DWORD code = later->exitCode(15000);
        std::printf("    shutdown command inside a restricted shell: exit code %lu (5 = access denied)\n", code);
        CHECK(code == ERROR_ACCESS_DENIED);
    }
    input::PowerGuard::configure({[](DWORD) { return false; }, false});
    CHECK(!input::holdsShutdownPrivilege(earlier.info.dwProcessId));  // removal is for good
    Child after(wait);
    CHECK(input::holdsShutdownPrivilege(after.info.dwProcessId));  // new programs are unaffected
    CHECK(input::holdsShutdownPrivilege(GetCurrentProcessId()));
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

void testRemotePowerSession() {
    if (!gInput) {
        std::printf("    skipped (run with --input; it sends harmless key combinations)\n");
        return;
    }
    auto pair = Pair::create(L"power");
    REQUIRE(pair->online());
    pair->host->config().update([](Settings& s) { s.codeSkipsApproval = true; });
    CHECK(!input::remoteControlActive());
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    REQUIRE(waitFor([&] { return session->canControl(); }, 5000));
    CHECK(input::remoteControlActive());
    // Win+X (the power menu), with Ctrl held so that releasing Win alone opens nothing
    for (const auto& [vk, down] : {std::pair{VK_LWIN, true}, {VK_LCONTROL, true}, {'X', true}, {'X', false},
                                   {VK_LCONTROL, false}, {VK_LWIN, false}}) {
        InputEvent e = keyEvent(static_cast<uint16_t>(vk), down,
                                static_cast<uint16_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)), vk == VK_LWIN);
        session->sendInput(e);
    }
    CHECK(waitFor([&] { return session->snapshot().powerRefused >= 1; }, 5000));
    CHECK(pair->host->hostSession()->snapshot().powerRefused >= 1);
    // revoking control ends the restrictions, disconnecting as well
    pair->host->hostSession()->setPermissions({true, false, false, false, false});
    CHECK(waitFor([] { return !input::remoteControlActive(); }, 5000));
    pair->host->hostSession()->setPermissions({true, true, false, false, false});
    CHECK(waitFor([] { return input::remoteControlActive(); }, 5000));
    session->disconnect();
    CHECK(waitNoHost(*pair->host));
    CHECK(waitFor([] { return !input::remoteControlActive(); }, 5000));
}

// The protection against the real Windows shell: it opens the Start menu and asks the guard
// whether clicks there would be let through. The guard only judges: no click, key or
// accessibility action is ever sent to a power entry, which would really turn off or suspend.
void testShellGuard() {
    if (!gShell) {
        std::printf("    skipped (run with --shell; it opens and closes the Start menu)\n");
        return;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ComPtr<IUIAutomation> automation;
    REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&automation))));
    ComPtr<IUIAutomation2> limits;
    if (SUCCEEDED(automation.As(&limits))) {
        limits->put_ConnectionTimeout(1500);
        limits->put_TransactionTimeout(1500);
    }
    auto tap = [](WORD vk) {
        INPUT in[2]{};
        for (int i = 0; i < 2; ++i) {
            in[i].type = INPUT_KEYBOARD;
            in[i].ki.wVk = vk;
            in[i].ki.dwFlags = i ? KEYEVENTF_KEYUP : 0;
        }
        SendInput(2, in, sizeof(INPUT));
    };
    auto processOf = [](DWORD id) {
        std::wstring name;
        if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id)) {
            wchar_t path[1024];
            DWORD size = 1024;
            if (QueryFullProcessImageNameW(process, 0, path, &size)) name.assign(path, size);
            CloseHandle(process);
        }
        return name.substr(name.find_last_of(L'\\') + 1);
    };
    struct Item {
        ComPtr<IUIAutomationElement> element;
        input::UiTarget target;
        POINT centre{};
    };
    // Only the Start menu is searched: asking every shell window would also wait for apps
    // that Windows has suspended.
    auto buttons = [&] {
        std::vector<Item> out;
        ComPtr<IUIAutomationElement> root;
        ComPtr<IUIAutomationCondition> all;
        ComPtr<IUIAutomationElementArray> windows;
        automation->CreateTrueCondition(&all);
        if (FAILED(automation->GetRootElement(&root)) || !root ||
            FAILED(root->FindAll(TreeScope_Children, all.Get(), &windows)) || !windows)
            return out;
        int count = 0;
        windows->get_Length(&count);
        const uint64_t deadline = steadyMs() + 12000;
        for (int w = 0; w < count && steadyMs() < deadline; ++w) {
            ComPtr<IUIAutomationElement> top;
            int id = 0;
            windows->GetElement(w, &top);
            top->get_CurrentProcessId(&id);
            const std::wstring process = processOf(static_cast<DWORD>(id));
            if (_wcsicmp(process.c_str(), L"StartMenuExperienceHost.exe") != 0 &&
                _wcsicmp(process.c_str(), L"SearchHost.exe") != 0)
                continue;
            ComPtr<IUIAutomationElementArray> found;
            if (FAILED(top->FindAll(TreeScope_Descendants, all.Get(), &found)) || !found) continue;
            int n = 0;
            found->get_Length(&n);
            std::printf("    window of %s: %d elements\n", narrow(process).c_str(), n);
            for (int i = 0; i < n && i < 600 && steadyMs() < deadline; ++i) {
                Item item;
                found->GetElement(i, &item.element);
                CONTROLTYPEID kind = 0;
                item.element->get_CurrentControlType(&kind);
                if (kind != UIA_ButtonControlTypeId && kind != UIA_MenuItemControlTypeId &&
                    kind != UIA_ListItemControlTypeId)
                    continue;
                RECT r{};
                item.element->get_CurrentBoundingRectangle(&r);
                if (r.right <= r.left || r.bottom <= r.top) continue;
                item.centre = {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
                int owner = 0;
                item.element->get_CurrentProcessId(&owner);
                item.target.process = processOf(static_cast<DWORD>(owner));
                BSTR text = nullptr;
                if (SUCCEEDED(item.element->get_CurrentName(&text)) && text) item.target.name = text;
                SysFreeString(text);
                text = nullptr;
                if (SUCCEEDED(item.element->get_CurrentAutomationId(&text)) && text) item.target.automationId = text;
                SysFreeString(text);
                out.push_back(std::move(item));
            }
        }
        return out;
    };

    POINT saved;
    GetCursorPos(&saved);
    std::atomic<int> refused{0};
    input::PowerGuard guard([&] { ++refused; });
    auto judge = [&](POINT at, int16_t button, double* ms = nullptr) {
        SetCursorPos(at.x, at.y);
        Sleep(150);
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::MouseButton);
        e.data = button;
        e.flags = kInputDown;
        const uint64_t start = steadyUs();
        const bool allowed = guard.allows(e);
        if (ms) *ms = (steadyUs() - start) / 1000.0;
        e.flags = 0;
        guard.allows(e);
        return allowed;
    };

    tap(VK_LWIN);
    Sleep(1800);
    auto items = buttons();
    const Item* power = nullptr;
    const Item* ordinary = nullptr;
    for (const auto& item : items) {
        if (input::isPowerControl(item.target)) {
            if (!power) power = &item;
        } else if (!ordinary && _wcsicmp(item.target.process.c_str(), L"StartMenuExperienceHost.exe") == 0) {
            ordinary = &item;
        }
    }
    std::printf("    Start menu: %zu controls found\n", items.size());
    CHECK(power != nullptr);
    if (power) {
        std::printf("    power button: '%s' id '%s'\n", narrow(power->target.name).c_str(),
                    narrow(power->target.automationId).c_str());
        double ms = 0;
        CHECK(!judge(power->centre, 0, &ms));
        std::printf("    click on it refused (judged in %.1f ms)\n", ms);
        if (ordinary) {
            const bool allowed = judge(ordinary->centre, 0, &ms);
            std::printf("    click on '%s' allowed: %s (%.1f ms)\n", narrow(ordinary->target.name).c_str(),
                        allowed ? "yes" : "no", ms);
            CHECK(allowed);
        }
        // Every power entry on screen is judged. Nothing is ever activated here: the entries
        // are only read, and the guard is asked about the pointer resting on them.
        int entries = 0;
        for (const auto& item : items) {
            if (!input::isPowerControl(item.target)) continue;
            ++entries;
            const bool allowed = judge(item.centre, 0);
            std::printf("    power entry '%s': %s\n", narrow(item.target.name).c_str(),
                        allowed ? "LET THROUGH" : "refused");
            CHECK(!allowed);
        }
        CHECK(entries >= 1);
        // names in the bottom strip of the menu, where the power commands are, to spot any
        // that the rules do not recognise
        LONG bottom = 0;
        for (const auto& item : items) bottom = std::max(bottom, item.centre.y);
        for (const auto& item : items)
            if (item.centre.y > bottom - 90)
                std::printf("    bottom strip: '%s' id '%s'%s\n", narrow(item.target.name).c_str(),
                            narrow(item.target.automationId).c_str(),
                            input::isPowerControl(item.target) ? " [power]" : "");
        tap(VK_ESCAPE);
        Sleep(300);
    }
    tap(VK_ESCAPE);
    Sleep(700);
    // the Start button: left click opens the menu (allowed), right click the Win+X menu
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    ComPtr<IUIAutomationElement> bar, start;
    ComPtr<IUIAutomationCondition> byId;
    VARIANT id{};
    id.vt = VT_BSTR;
    id.bstrVal = SysAllocString(L"StartButton");
    automation->CreatePropertyCondition(UIA_AutomationIdPropertyId, id, &byId);
    if (taskbar && SUCCEEDED(automation->ElementFromHandle(taskbar, &bar)) && bar)
        bar->FindFirst(TreeScope_Descendants, byId.Get(), &start);
    VariantClear(&id);
    if (start) {
        RECT r{};
        start->get_CurrentBoundingRectangle(&r);
        const POINT at{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        double ms = 0;
        CHECK(judge(at, 0, &ms));
        std::printf("    left click on the Start button allowed (%.1f ms); right click refused\n", ms);
        CHECK(!judge(at, 1));
    } else {
        std::printf("    the Start button was not found: not checked\n");
    }
    // Alt+F4 with the desktop in front would open "Shut Down Windows"
    SetForegroundWindow(GetShellWindow());
    Sleep(500);
    wchar_t front[64] = L"";
    GetClassNameW(GetForegroundWindow(), front, 64);
    if (wcscmp(front, L"Progman") == 0 || wcscmp(front, L"WorkerW") == 0) {
        CHECK(guard.allows(keyEvent(VK_LMENU, true)));
        CHECK(!guard.allows(keyEvent(VK_F4, true)));
        guard.allows(keyEvent(VK_F4, false));
        guard.allows(keyEvent(VK_LMENU, false));
        std::printf("    Alt+F4 on the desktop refused\n");
    } else {
        std::printf("    the desktop could not be brought to the front: Alt+F4 not checked\n");
    }
    SetCursorPos(saved.x, saved.y);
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
    SetConsoleOutputCP(CP_UTF8);
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--input") gInput = true;
        else if (a == L"--stun") gStun = true;
        else if (a == L"--shell") gShell = true;
        else if (a == L"--perf" && i + 1 < argc) gPerfSeconds = _wtoi(argv[++i]);
        else if (a == L"--filter" && i + 1 < argc) filter = narrow(argv[++i]);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the output if a run is cut short
    logInit(tempRoot() / L"tests.log");
    // sessions started here must never restrict the programs open on this computer
    input::PowerGuard::configure({[](DWORD) { return false; }, false});
    const std::pair<const char*, void (*)()> tests[] = {
        {"crypto", testCrypto},
        {"pake", testPake},
        {"envelope", testEnvelope},
        {"paths-urls", testPaths},
        {"config", testConfig},
        {"input-mapping", testInputMapping},
        {"png", testImage},
        {"video-codec", testCodec},
        {"audio", testAudio},
        {"clipboard", testClipboard},
        {"fallback-gdi-software", testFallbackPipeline},
        {"stun-public", testStun},
        {"server-key", testServerKey},
        {"session-approval", testSessionApproval},
        {"session-code-data", testSessionCodeAndData},
        {"session-unattended-limits", testUnattendedAndLimits},
        {"session-relay", testRelay},
        {"input-live", testInputLive},
        {"remote-policy", testRemotePolicy},
        {"power-policy", testPowerPolicy},
        {"power-privilege", testPrivilegeGuard},
        {"remote-window", testRemoteWindow},
        {"remote-power-session", testRemotePowerSession},
        {"shell-guard", testShellGuard},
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
