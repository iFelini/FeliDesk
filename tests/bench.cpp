// End-to-end latency and frame-rate benchmark between two engines on this machine.
//
// A probe window redraws at the monitor refresh rate (or at --source N frames per second,
// like a video or a game running at a fixed rate) and paints a frame number as black and
// white blocks. The viewer reads those blocks back from the decoded picture, so the figures
// cover everything from drawing on the host to a decoded frame at the viewer, independently
// of the program's own timestamps. Input latency is measured with F24 key presses that a
// keyboard hook intercepts (and swallows) as soon as they are injected; the probe window
// shows how many it has seen, which gives the "key press to updated picture" time.
//
//   felidesk_bench [--seconds N] [--fps N] [--height H] [--sharp] [--source N]
//
// The probe window is visible on the primary monitor while the test runs. The mouse and the
// real keyboard are not touched.
#include <windows.h>

#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "core/log.h"
#include "input/injector.h"
#include "input/power_guard.h"
#include "session/engine.h"
#include "video/d3d.h"

using namespace fd;

namespace {

constexpr int kProbeW = 1280, kProbeH = 720, kProbeX = 64, kProbeY = 96;
constexpr int kBlock = 32;
constexpr int kCounterBits = 24, kInputBits = 8;
constexpr int kBlocks = 2 + kCounterBits + kInputBits + 1;  // guards, values, parity
constexpr size_t kHistory = 1 << 16;

struct Shared {
    std::atomic<uint64_t> drawnAt[kHistory];
    std::atomic<uint32_t> inputSeen{0};
    std::atomic<uint64_t> inputSentAt[256];
    std::atomic<uint64_t> pressSentAt{0};
    std::mutex mutex;
    std::vector<double> inputMs;
    std::atomic<bool> measuring{false};
    std::atomic<uint64_t> probeFrames{0};
} gShared;

unsigned parityOf(uint32_t v) {
    unsigned p = 0;
    for (; v; v >>= 1) p ^= v & 1;
    return p;
}

// ---------------------------------------------------------------- probe window

class Probe {
public:
    Probe(const RECT& monitor, int sourceFps)
        : monitor_(monitor), sourceFps_(sourceFps), thread_([this] { run(); }) {}
    ~Probe() {
        stop_ = true;
        thread_.join();
    }

private:
    void run() {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"FeliDeskBenchProbe";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                      L"FeliDesk benchmark", WS_POPUP, monitor_.left + kProbeX,
                                      monitor_.top + kProbeY, kProbeW, kProbeH, nullptr, nullptr, wc.hInstance,
                                      nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        const auto device = video::createDevice();
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        checkHr(device.device.As(&dxgi), "dxgi device");
        checkHr(dxgi->GetAdapter(&adapter), "adapter");
        checkHr(adapter->GetParent(IID_PPV_ARGS(&factory)), "factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = kProbeW;
        desc.Height = kProbeH;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> swap;
        checkHr(factory->CreateSwapChainForHwnd(device.device.Get(), window, &desc, nullptr, nullptr, &swap),
                       "swap chain");
        // one frame in flight: the probe itself should add as little delay as possible
        ComPtr<IDXGIDevice1> latency;
        if (SUCCEEDED(device.device.As(&latency))) latency->SetMaximumFrameLatency(1);
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                              TIMER_ALL_ACCESS);
        uint64_t due = steadyUs();
        ComPtr<ID3D11DeviceContext1> context;
        checkHr(device.context.As(&context), "context");
        uint32_t counter = 0;
        while (!stop_) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            ComPtr<ID3D11Texture2D> back;
            ComPtr<ID3D11RenderTargetView> view;
            if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back))) ||
                FAILED(device.device->CreateRenderTargetView(back.Get(), nullptr, &view)))
                break;
            const float ground[4] = {0.10f, 0.11f, 0.14f, 1};
            context->ClearRenderTargetView(view.Get(), ground);
            // moving content, so that the encoder always has real work to do
            for (int i = 0; i < 28; ++i) {
                const LONG x = static_cast<LONG>((counter * (2 + i % 6) + i * 131) % (kProbeW - 150));
                const LONG y = static_cast<LONG>(80 + (counter * (i % 3) + i * 67) % (kProbeH - 160));
                const D3D11_RECT r{x, y, x + 150, y + 60};
                const float color[4] = {((i * 53) % 255) / 255.0f, ((i * 97 + counter) % 255) / 255.0f,
                                        ((i * 29) % 255) / 255.0f, 1};
                context->ClearView(view.Get(), color, &r, 1);
            }
            const uint32_t value = counter & ((1u << kCounterBits) - 1);
            const uint32_t inputs = gShared.inputSeen.load() & 0xFF;
            for (int b = 0; b < kBlocks; ++b) {
                bool on;
                if (b == 0) on = true;
                else if (b == 1) on = false;
                else if (b < 2 + kCounterBits) on = (value >> (b - 2)) & 1;
                else if (b < 2 + kCounterBits + kInputBits) on = (inputs >> (b - 2 - kCounterBits)) & 1;
                else on = (parityOf(value) ^ parityOf(inputs)) != 0;
                const D3D11_RECT r{b * kBlock, 0, (b + 1) * kBlock, kBlock};
                const float c = on ? 1.0f : 0.0f;
                const float color[4] = {c, c, c, 1};
                context->ClearView(view.Get(), color, &r, 1);
            }
            gShared.drawnAt[value % kHistory] = steadyUs();
            if (FAILED(swap->Present(sourceFps_ ? 0 : 1, 0))) break;
            if (sourceFps_) {
                due += 1000000 / sourceFps_;
                const uint64_t now = steadyUs();
                if (due > now && timer) {
                    LARGE_INTEGER wait;
                    wait.QuadPart = -static_cast<LONGLONG>(due - now) * 10;
                    if (SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
                } else {
                    due = now;
                }
            }
            ++counter;
            ++gShared.probeFrames;
        }
        if (timer) CloseHandle(timer);
        DestroyWindow(window);
    }

    RECT monitor_;
    int sourceFps_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// ---------------------------------------------------------------- injected key hook

LRESULT CALLBACK keyHook(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        const auto& key = *reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
        if (key.vkCode == VK_F24 && key.dwExtraInfo == input::kInjectedTag) {
            if (w == WM_KEYDOWN || w == WM_SYSKEYDOWN) {
                const uint64_t now = steadyUs(), sent = gShared.pressSentAt.exchange(0);
                if (sent) {
                    const uint32_t seq = gShared.inputSeen.load() + 1;
                    gShared.inputSentAt[seq & 0xFF] = sent;
                    gShared.inputSeen = seq;
                    if (gShared.measuring) {
                        std::lock_guard lock(gShared.mutex);
                        gShared.inputMs.push_back((now - sent) / 1000.0);
                    }
                }
            }
            return 1;  // nobody else sees the test key
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

class KeyHook {
public:
    KeyHook() : thread_([this] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyHook, GetModuleHandleW(nullptr), 0);
        id_ = GetCurrentThreadId();
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
        if (hook) UnhookWindowsHookEx(hook);
    }) {
        while (!id_) Sleep(1);
    }
    ~KeyHook() {
        PostThreadMessageW(id_, WM_QUIT, 0, 0);
        thread_.join();
    }

private:
    std::atomic<DWORD> id_{0};
    std::thread thread_;
};

// ---------------------------------------------------------------- viewer side reader

class Reader {
public:
    Reader(video::Device device, const RECT& monitor) : device_(std::move(device)), monitor_(monitor) {}

    void read(ViewerSession& session) {
        session.receiver().withFrame([&](ID3D11Texture2D* frame, int w, int h) { sample(frame, w, h); });
    }

    std::mutex mutex;
    std::vector<double> latencyMs, intervalMs, inputPictureMs;
    uint64_t frames = 0, unreadable = 0;
    int width = 0, height = 0;

private:
    void sample(ID3D11Texture2D* frame, int w, int h) {
        const uint64_t now = steadyUs();
        const double sx = static_cast<double>(w) / (monitor_.right - monitor_.left);
        const double sy = static_cast<double>(h) / (monitor_.bottom - monitor_.top);
        const UINT left = static_cast<UINT>(kProbeX * sx) & ~1u, top = static_cast<UINT>(kProbeY * sy) & ~1u;
        const UINT boxW = (static_cast<UINT>(kBlocks * kBlock * sx) + 4) & ~1u;
        const UINT boxH = (static_cast<UINT>(kBlock * sy) + 4) & ~1u;
        if (left + boxW > static_cast<UINT>(w) || top + boxH > static_cast<UINT>(h)) return;
        D3D11_TEXTURE2D_DESC desc{};
        if (staging_) staging_->GetDesc(&desc);
        if (!staging_ || desc.Width != boxW || desc.Height != boxH)
            staging_ = video::createTexture(device_.device.Get(), boxW, boxH, DXGI_FORMAT_NV12, 0,
                                            D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
        const D3D11_BOX box{left, top, 0, left + boxW, top + boxH, 1};
        device_.context->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, frame, 0, &box);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(device_.context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
        bool bits[kBlocks];
        const int row = static_cast<int>((kProbeY + kBlock / 2) * sy) - static_cast<int>(top);
        for (int b = 0; b < kBlocks; ++b) {
            const int col = static_cast<int>((kProbeX + b * kBlock + kBlock / 2) * sx) - static_cast<int>(left);
            bits[b] = static_cast<const uint8_t*>(map.pData)[static_cast<size_t>(row) * map.RowPitch + col] > 125;
        }
        device_.context->Unmap(staging_.Get(), 0);
        uint32_t value = 0, inputs = 0;
        for (int b = 0; b < kCounterBits; ++b) value |= static_cast<uint32_t>(bits[2 + b]) << b;
        for (int b = 0; b < kInputBits; ++b) inputs |= static_cast<uint32_t>(bits[2 + kCounterBits + b]) << b;
        const bool valid = bits[0] && !bits[1] && bits[kBlocks - 1] == ((parityOf(value) ^ parityOf(inputs)) != 0);

        std::lock_guard lock(mutex);
        width = w;
        height = h;
        if (!gShared.measuring) {
            last_ = value;
            lastInputs_ = inputs;
            lastAt_ = 0;
            return;
        }
        if (!valid) {
            ++unreadable;
            return;
        }
        if (value == last_) return;  // the same picture again
        last_ = value;
        ++frames;
        const uint64_t drawn = gShared.drawnAt[value % kHistory];
        if (drawn && now >= drawn && now - drawn < 5000000) latencyMs.push_back((now - drawn) / 1000.0);
        if (lastAt_) intervalMs.push_back((now - lastAt_) / 1000.0);
        lastAt_ = now;
        if (inputs != lastInputs_) {
            lastInputs_ = inputs;
            const uint64_t sent = gShared.inputSentAt[inputs];
            if (sent && now >= sent && now - sent < 5000000) inputPictureMs.push_back((now - sent) / 1000.0);
        }
    }

    video::Device device_;
    RECT monitor_;
    ComPtr<ID3D11Texture2D> staging_;
    uint32_t last_ = 0xFFFFFFFF, lastInputs_ = 0;
    uint64_t lastAt_ = 0;
};

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * (v.size() - 1) + 0.5)];
}

bool waitFor(const std::function<bool()>& cond, unsigned ms) {
    const uint64_t end = steadyMs() + ms;
    while (steadyMs() < end) {
        if (cond()) return true;
        Sleep(20);
    }
    return cond();
}

uint64_t processCpuMs() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto v = [](FILETIME f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    return (v(k) + v(u)) / 10000;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    int seconds = 20, fps = 60, height = 0, source = 0;
    bool sharp = false;
    fs::path serveDir, connectDir;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--seconds" && i + 1 < argc) seconds = _wtoi(argv[++i]);
        else if (a == L"--fps" && i + 1 < argc) fps = _wtoi(argv[++i]);
        else if (a == L"--height" && i + 1 < argc) height = _wtoi(argv[++i]);
        else if (a == L"--sharp") sharp = true;
        else if (a == L"--source" && i + 1 < argc) source = _wtoi(argv[++i]);
        else if (a == L"--serve" && i + 1 < argc) serveDir = argv[++i];
        else if (a == L"--connect" && i + 1 < argc) connectDir = argv[++i];
    }
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const fs::path root = fs::temp_directory_path() / (L"felidesk-bench-" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(root);
    logInit(root / L"bench.log");
    // the protection runs (so its cost is measured) but never touches programs on this computer
    input::PowerGuard::configure({[](DWORD) { return false; }, false});

    // The host and the viewer can also run in two processes (--serve and --connect on the
    // same folder), which allows a viewer and a host of different versions to be tested.
    const uint16_t port = static_cast<uint16_t>(25000 + crypto::randomBelow(2000));
    std::unique_ptr<Engine> host, viewer;
    std::string serverKey, hostId, code, serverUrl = "127.0.0.1:" + std::to_string(port);
    if (connectDir.empty()) {
        host = std::make_unique<Engine>(root / L"host");
        host->config().update([&](Settings& s) {
            s.hostServer = true;
            s.serverPort = port;
            s.stunServer = "";
            s.syncClipboard = false;
            s.codeSkipsApproval = true;
            s.renewCodeAfterSession = false;
        });
        host->start();
        if (!waitFor([&] { return host->network().status == net::ServerStatus::Online; }, 8000)) {
            std::printf("host did not come online\n");
            return 1;
        }
        serverKey = host->config().settings().serverKey;
        hostId = host->myId();
        code = host->temporaryCode();
    }
    if (!serveDir.empty()) {
        // test values that live only as long as this process
        const std::string info = serverUrl + "\n" + serverKey + "\n" + hostId + "\n" + code + "\n";
        fs::create_directories(serveDir);
        fs::remove(serveDir / L"stop");
        writeFileAtomic(serveDir / L"host.txt", info.data(), info.size());
        std::printf("serving\n");
        std::fflush(stdout);
        const uint64_t end = steadyMs() + 180000;
        while (steadyMs() < end && !fs::exists(serveDir / L"stop")) Sleep(100);
        fs::remove(serveDir / L"host.txt");
        host->shutdown();
        CoUninitialize();
        return 0;
    }
    if (!connectDir.empty()) {
        if (!waitFor([&] { return fs::exists(connectDir / L"host.txt"); }, 15000)) {
            std::printf("no host to connect to\n");
            return 1;
        }
        const auto raw = readFile(connectDir / L"host.txt");
        if (!raw) return 1;
        std::vector<std::string> lines(1);
        for (uint8_t c : *raw)
            if (c == '\n') lines.emplace_back();
            else lines.back() += static_cast<char>(c);
        if (lines.size() < 4) return 1;
        serverUrl = lines[0];
        serverKey = lines[1];
        hostId = lines[2];
        code = lines[3];
    }
    viewer = std::make_unique<Engine>(root / L"viewer");
    viewer->config().update([&](Settings& s) {
        s.serverUrl = serverUrl;
        s.serverKey = serverKey;
        s.stunServer = "";
        s.syncClipboard = false;
        s.playAudio = false;
    });
    viewer->start();
    if (!waitFor([&] { return viewer->network().status == net::ServerStatus::Online; }, 8000)) {
        std::printf("viewer did not come online\n");
        return 1;
    }

    const auto monitors = video::enumerateMonitors();
    if (monitors.empty()) return 1;
    const RECT monitor = monitors[0].rect;
    const auto device = video::createDevice();
    Reader reader(device, monitor);
    std::string error;
    auto session = viewer->connect({hostId, AuthMethod::Code, code, false}, error);
    if (!session) {
        std::printf("connect error: %s\n", error.c_str());
        return 1;
    }
    session->receiver().setOutput(device, [&] { reader.read(*session); });
    if (!waitFor([&] { return session->snapshot().state == ViewerState::Active; }, 20000)) {
        std::printf("session did not start (%s)\n", session->snapshot().endReason.c_str());
        return 1;
    }
    StreamPreferences prefs = session->snapshot().preferences;
    prefs.fps = fps;
    prefs.maxHeight = height;
    prefs.quality = sharp ? Quality::Sharp : Quality::Auto;
    prefs.audio = false;
    session->setPreferences(prefs);

    {
        Probe probe(monitor, source);
        KeyHook hook;
        Sleep(5000);  // warm-up: encoder rebuild and bitrate ramp
        const uint64_t cpu0 = processCpuMs(), start = steadyMs(), probe0 = gShared.probeFrames;
        const uint64_t lost0 = session->receiver().stats().framesLost;
        gShared.measuring = true;
        double encodeMs = 0, decodeMs = 0, kbps = 0, hostFps = 0;
        int samples = 0;
        uint64_t nextSample = start + 1000, nextKey = start + 100;
        while (steadyMs() - start < static_cast<uint64_t>(seconds) * 1000) {
            const uint64_t now = steadyMs();
            if (now >= nextKey) {
                // an uneven period, so presses do not line up with the frame clock
                nextKey = now + 150 + crypto::randomBelow(100);
                InputEvent e{};
                e.type = static_cast<uint8_t>(InputType::Key);
                e.vk = VK_F24;
                e.flags = kInputDown;
                gShared.pressSentAt = steadyUs();
                session->sendInput(e);
                e.flags = 0;
                session->sendInput(e);
            }
            if (now >= nextSample) {
                nextSample += 1000;
                if (auto h = host ? host->hostSession() : nullptr) {
                    const auto hs = h->snapshot().video;
                    encodeMs += hs.encodeMs;
                    hostFps += hs.sentFps;
                }
                const auto rs = session->receiver().stats();
                decodeMs += rs.decodeMs;
                kbps += rs.kbps;
                ++samples;
            }
            Sleep(5);
        }
        gShared.measuring = false;
        const double elapsed = (steadyMs() - start) / 1000.0;
        const double cpu = (processCpuMs() - cpu0) * 0.1 / elapsed;
        const double probeFps = (gShared.probeFrames - probe0) / elapsed;
        const auto h = host ? host->hostSession() : nullptr;
        const auto video = h ? h->snapshot().video : video::PipelineStats{};
        const uint64_t lost = session->receiver().stats().framesLost - lost0;
        std::lock_guard lock(reader.mutex);
        std::lock_guard inputLock(gShared.mutex);
        const double stutter =
            reader.intervalMs.empty()
                ? 0
                : 100.0 * std::count_if(reader.intervalMs.begin(), reader.intervalMs.end(),
                                        [&](double v) { return v > 1500.0 / std::min(fps, 200); }) /
                      reader.intervalMs.size();
        const int n = std::max(samples, 1);
        std::printf("BENCH requested %d fps, max height %d, %s\n", fps, height, sharp ? "sharp" : "auto");
        std::printf("  stream        %dx%d, %s, probe drawing at %.0f fps\n", reader.width, reader.height,
                    video.encoder.c_str(), probeFps);
        std::printf("  frames        %.1f distinct pictures/s (host sent %.1f/s), %.1f%% late intervals, lost %llu, "
                    "unreadable %llu\n",
                    reader.frames / elapsed, hostFps / n, stutter, static_cast<unsigned long long>(lost),
                    static_cast<unsigned long long>(reader.unreadable));
        std::printf("  interval ms   median %.1f  p95 %.1f  p99 %.1f\n", percentile(reader.intervalMs, 0.5),
                    percentile(reader.intervalMs, 0.95), percentile(reader.intervalMs, 0.99));
        std::printf("  draw->decoded median %.1f  p95 %.1f  p99 %.1f ms\n", percentile(reader.latencyMs, 0.5),
                    percentile(reader.latencyMs, 0.95), percentile(reader.latencyMs, 0.99));
        std::printf("  key->injected median %.2f  p95 %.2f  p99 %.2f ms (%zu presses)\n",
                    percentile(gShared.inputMs, 0.5), percentile(gShared.inputMs, 0.95),
                    percentile(gShared.inputMs, 0.99), gShared.inputMs.size());
        std::printf("  key->picture  median %.1f  p95 %.1f ms (%zu)\n", percentile(reader.inputPictureMs, 0.5),
                    percentile(reader.inputPictureMs, 0.95), reader.inputPictureMs.size());
        std::printf("  encode %.2f ms, decode %.2f ms, %.1f Mbit/s, CPU %.1f%% of one core (host+viewer+probe)\n",
                    encodeMs / n, decodeMs / n, kbps / n / 1000, cpu);
    }
    session->receiver().clearOutput();
    session->disconnect();
    if (host) waitFor([&] { return !host->hostSession(); }, 5000);
    else Sleep(1000);
    viewer->shutdown();
    if (host) host->shutdown();
    CoUninitialize();
    return 0;
}
