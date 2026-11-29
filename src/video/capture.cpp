#include "video/capture.h"

#include <algorithm>
#include <atomic>
#include <mutex>

#include "core/log.h"

namespace fd::video {
namespace {

class DuplicationCapture final : public ScreenCapture {
public:
    explicit DuplicationCapture(const MonitorInfo& m) {
        monitor_ = m;
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput1> output;
        if (!findOutput(m.device, adapter, output)) throw std::runtime_error("monitor has no DXGI output");
        device_ = createDevice(adapter.Get());
        HRESULT hr = output->DuplicateOutput(device_.device.Get(), &duplication_);
        checkHr(hr, "DuplicateOutput");
        DXGI_OUTDUPL_DESC desc{};
        duplication_->GetDesc(&desc);
        rotation_ = desc.Rotation == DXGI_MODE_ROTATION_ROTATE90    ? 90
                    : desc.Rotation == DXGI_MODE_ROTATION_ROTATE180 ? 180
                    : desc.Rotation == DXGI_MODE_ROTATION_ROTATE270 ? 270
                                                                    : 0;
    }

    CaptureResult acquire(unsigned timeoutMs) override {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return CaptureResult::Unchanged;
        if (FAILED(hr)) return CaptureResult::Lost;
        CaptureResult result = CaptureResult::Unchanged;
        // LastPresentTime == 0 means only the mouse pointer moved.
        if (info.LastPresentTime.QuadPart != 0 || !texture_) {
            ComPtr<ID3D11Texture2D> frame;
            if (SUCCEEDED(resource.As(&frame))) {
                D3D11_TEXTURE2D_DESC desc{};
                frame->GetDesc(&desc);
                if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
                    duplication_->ReleaseFrame();
                    return CaptureResult::Lost;
                }
                D3D11_TEXTURE2D_DESC mine{};
                if (texture_) texture_->GetDesc(&mine);
                if (!texture_ || mine.Width != desc.Width || mine.Height != desc.Height)
                    texture_ = createTexture(device_.device.Get(), desc.Width, desc.Height, desc.Format,
                                             D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
                device_.context->CopyResource(texture_.Get(), frame.Get());
                result = CaptureResult::NewImage;
            }
        }
        duplication_->ReleaseFrame();
        return result;
    }

    const char* backend() const override { return "DXGI Desktop Duplication"; }

private:
    ComPtr<IDXGIOutputDuplication> duplication_;
};

class GdiCapture final : public ScreenCapture {
public:
    explicit GdiCapture(const MonitorInfo& m) {
        monitor_ = m;
        device_ = createDevice();
        screen_ = GetDC(nullptr);
        memory_ = CreateCompatibleDC(screen_);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = m.width();
        bi.bmiHeader.biHeight = -m.height();
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bitmap_ = CreateDIBSection(screen_, &bi, DIB_RGB_COLORS, &bits_, nullptr, 0);
        if (!bitmap_) {
            cleanup();
            throw std::runtime_error("GDI capture unavailable");
        }
        old_ = SelectObject(memory_, bitmap_);
        texture_ = createTexture(device_.device.Get(), static_cast<UINT>(m.width()), static_cast<UINT>(m.height()),
                                 DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    }
    ~GdiCapture() override { cleanup(); }

    CaptureResult acquire(unsigned timeoutMs) override {
        // Limit GDI to about 30 captures per second; it is considerably more expensive.
        const uint64_t now = steadyMs();
        if (now - lastCapture_ < 33) {
            Sleep(std::min<DWORD>(timeoutMs, static_cast<DWORD>(33 - (now - lastCapture_))));
            return CaptureResult::Unchanged;
        }
        lastCapture_ = now;
        if (!BitBlt(memory_, 0, 0, monitor_.width(), monitor_.height(), screen_, monitor_.rect.left, monitor_.rect.top,
                    SRCCOPY | CAPTUREBLT))
            return CaptureResult::Lost;
        GdiFlush();
        const size_t bytes = static_cast<size_t>(monitor_.width()) * monitor_.height() * 4;
        // cheap change detection (FNV-1a over 64-bit words)
        uint64_t hash = 1469598103934665603ull;
        auto words = static_cast<const uint64_t*>(bits_);
        for (size_t i = 0; i < bytes / 8; ++i) hash = (hash ^ words[i]) * 1099511628211ull;
        if (hash == lastHash_) return CaptureResult::Unchanged;
        lastHash_ = hash;
        device_.context->UpdateSubresource(texture_.Get(), 0, nullptr, bits_,
                                           static_cast<UINT>(monitor_.width()) * 4, 0);
        return CaptureResult::NewImage;
    }

    const char* backend() const override { return "GDI"; }

private:
    void cleanup() {
        if (old_) SelectObject(memory_, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (memory_) DeleteDC(memory_);
        if (screen_) ReleaseDC(nullptr, screen_);
    }
    HDC screen_ = nullptr, memory_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    void* bits_ = nullptr;
    uint64_t lastCapture_ = 0, lastHash_ = 0;
};

std::mutex gStandInMutex;
std::vector<std::pair<HCURSOR, CursorState>> gStandIns;
std::atomic<uint64_t> gStandInSet{0};

bool standInFor(HCURSOR cursor, CursorState& state) {
    std::lock_guard lock(gStandInMutex);
    for (const auto& [handle, shape] : gStandIns) {
        if (handle != cursor) continue;
        state.width = shape.width;
        state.height = shape.height;
        state.hotX = shape.hotX;
        state.hotY = shape.hotY;
        state.pixels = shape.pixels;
        return true;
    }
    return false;
}

}  // namespace

// Renders a cursor over black and over white to recover its colour and transparency.
bool readCursor(HCURSOR cursor, CursorState& state) {
    ICONINFO info{};
    if (!GetIconInfo(cursor, &info)) return false;
    BITMAP bm{};
    GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof bm, &bm);
    const int w = bm.bmWidth;
    const int h = info.hbmColor ? bm.bmHeight : bm.bmHeight / 2;
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return false;

    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib) {
        HGDIOBJ old = SelectObject(dc, dib);
        const size_t size = static_cast<size_t>(w) * h * 4;
        Bytes black(size), white(size);
        for (int pass = 0; pass < 2; ++pass) {
            memset(bits, pass ? 0xFF : 0x00, size);
            DrawIconEx(dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL);
            GdiFlush();
            memcpy(pass ? white.data() : black.data(), bits, size);
        }
        state.pixels.assign(size, 0);
        for (size_t i = 0; i < size; i += 4) {
            const int diff = std::clamp(int(white[i + 1]) - int(black[i + 1]), -255, 255);
            if (diff < 0) {  // inverting pixel: show it as opaque black so it stays visible
                state.pixels[i + 3] = 255;
                continue;
            }
            const int alpha = 255 - diff;
            for (int c = 0; c < 3; ++c)
                state.pixels[i + c] = alpha ? static_cast<uint8_t>(std::min(255, black[i + c] * 255 / alpha)) : 0;
            state.pixels[i + 3] = static_cast<uint8_t>(alpha);
        }
        SelectObject(dc, old);
        DeleteObject(dib);
        state.width = w;
        state.height = h;
        state.hotX = static_cast<int>(info.xHotspot);
        state.hotY = static_cast<int>(info.yHotspot);
        ok = true;
    }
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}

void setCursorStandIns(std::vector<std::pair<HCURSOR, CursorState>> standIns) {
    std::lock_guard lock(gStandInMutex);
    // the same pointers again (brighter, fainter): nothing changes for whoever watches
    const bool same = std::equal(standIns.begin(), standIns.end(), gStandIns.begin(), gStandIns.end(),
                                 [](const auto& a, const auto& b) { return a.first == b.first; });
    gStandIns = std::move(standIns);
    if (!same) ++gStandInSet;
}

std::unique_ptr<ScreenCapture> ScreenCapture::create(const MonitorInfo& monitor, bool forceGdi) {
    if (!forceGdi) {
        try {
            return std::make_unique<DuplicationCapture>(monitor);
        } catch (const std::exception& e) {
            FD_WARN("desktop duplication unavailable ({}), using GDI", e.what());
        }
    }
    return std::make_unique<GdiCapture>(monitor);
}

bool CursorWatcher::poll(const MonitorInfo& monitor, CursorState& state) {
    CURSORINFO ci{};
    ci.cbSize = sizeof ci;
    if (!GetCursorInfo(&ci)) return false;
    const bool inside = PtInRect(&monitor.rect, ci.ptScreenPos) != 0;
    const bool visible = (ci.flags & CURSOR_SHOWING) != 0 && inside;
    const int x = ci.ptScreenPos.x - monitor.rect.left;
    const int y = ci.ptScreenPos.y - monitor.rect.top;
    bool changed = visible != state.visible || x != state.x || y != state.y;
    state.visible = visible;
    state.x = x;
    state.y = y;
    const uint64_t set = gStandInSet;
    if (ci.hCursor && (ci.hCursor != last_ || set != standIns_)) {
        standIns_ = set;
        CursorState shape = state;
        if (standInFor(ci.hCursor, shape) || readCursor(ci.hCursor, shape)) {
            shape.shapeSerial = state.shapeSerial + 1;
            state = std::move(shape);
            changed = true;
        }
        last_ = ci.hCursor;
    }
    return changed;
}

}  // namespace fd::video
