#include "input/clipboard.h"

#include <objbase.h>

#include <memory>

#include "core/image.h"
#include "core/log.h"

namespace fd::input {
namespace {

constexpr UINT kApply = WM_APP + 1;
constexpr UINT_PTR kDebounce = 1;

bool openClipboard(HWND owner) {
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(owner)) return true;
        Sleep(15);
    }
    return false;
}

// Password managers mark secrets with these formats; they are never forwarded.
bool isPrivate() {
    static const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static const UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    if (IsClipboardFormatAvailable(exclude)) return true;
    if (IsClipboardFormatAvailable(history)) {
        if (HANDLE h = GetClipboardData(history)) {
            auto p = static_cast<const DWORD*>(GlobalLock(h));
            const bool no = p && GlobalSize(h) >= sizeof(DWORD) && *p == 0;
            if (p) GlobalUnlock(h);
            return no;
        }
    }
    return false;
}

Bytes readImage() {
    HBITMAP handle = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    if (!handle) return {};
    BITMAP bm{};
    if (!GetObjectW(handle, sizeof bm, &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        static_cast<int64_t>(bm.bmWidth) * bm.bmHeight > 40'000'000)
        return {};
    Bitmap image;
    image.width = bm.bmWidth;
    image.height = bm.bmHeight;
    image.bgra.resize(static_cast<size_t>(image.width) * image.height * 4);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = image.width;
    bi.bmiHeader.biHeight = -image.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, handle, 0, image.height, image.bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != image.height) return {};
    for (size_t i = 3; i < image.bgra.size(); i += 4) image.bgra[i] = 255;
    Bytes png = encodePng(image);
    return png.size() <= kMaxClipboardImage ? png : Bytes{};
}

HGLOBAL globalCopy(const void* data, size_t size) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!h) return nullptr;
    if (void* p = GlobalLock(h)) {
        memcpy(p, data, size);
        GlobalUnlock(h);
        return h;
    }
    GlobalFree(h);
    return nullptr;
}

}  // namespace

ClipboardSync::ClipboardSync(std::function<void(const ClipboardData&)> changed) : changed_(std::move(changed)) {
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [this] { return started_; });
}

ClipboardSync::~ClipboardSync() {
    if (window_) PostMessageW(window_, WM_CLOSE, 0, 0);
    if (thread_.joinable()) thread_.join();
}

void ClipboardSync::apply(ClipboardData data) {
    auto heap = std::make_unique<ClipboardData>(std::move(data));
    if (window_ && PostMessageW(window_, kApply, 0, reinterpret_cast<LPARAM>(heap.get()))) heap.release();
}

LRESULT CALLBACK ClipboardSync::proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto self = reinterpret_cast<ClipboardSync*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CLIPBOARDUPDATE:
            // several formats arrive in bursts; read once things settle
            SetTimer(hwnd, kDebounce, 120, nullptr);
            return 0;
        case WM_TIMER:
            if (wp == kDebounce) {
                KillTimer(hwnd, kDebounce);
                if (self) self->onUpdate();
            }
            return 0;
        case kApply: {
            std::unique_ptr<ClipboardData> data(reinterpret_cast<ClipboardData*>(lp));
            if (self) self->write(*data);
            return 0;
        }
        case WM_CLOSE:
            RemoveClipboardFormatListener(hwnd);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ClipboardSync::run() {
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FeliDeskClipboard";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (window) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        AddClipboardFormatListener(window);
    }
    {
        std::lock_guard lock(mutex_);
        window_ = window;
        started_ = true;
    }
    ready_.notify_all();
    if (window) {
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    }
    CoUninitialize();
}

void ClipboardSync::onUpdate() {
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == ownSequence_) return;  // our own write
    if (!openClipboard(window_)) return;
    ClipboardData data;
    if (!isPrivate()) {
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (auto p = static_cast<const wchar_t*>(GlobalLock(h))) {
                const size_t max = GlobalSize(h) / sizeof(wchar_t);
                data.text = narrow(std::wstring_view(p, wcsnlen(p, max)));
                GlobalUnlock(h);
                if (data.text.size() > kMaxClipboardText) data.text.clear();
            }
        } else if (IsClipboardFormatAvailable(CF_BITMAP)) {
            data.png = readImage();
        }
    }
    CloseClipboard();
    if (data.empty() || (data.text == last_.text && data.png == last_.png)) return;
    last_ = data;
    if (changed_) changed_(data);
}

void ClipboardSync::write(const ClipboardData& data) {
    std::optional<Bitmap> image;
    if (!data.png.empty()) image = decodePng(data.png);
    if (data.text.empty() && !image) return;
    if (data.text == last_.text && data.png == last_.png) return;
    last_ = data;
    // re-encoding a pasted image yields different bytes, so remember what a re-read returns
    if (image) {
        for (size_t i = 3; i < image->bgra.size(); i += 4) image->bgra[i] = 255;
        last_.png = encodePng(*image);
    }
    if (!openClipboard(window_)) return;
    EmptyClipboard();
    if (!data.text.empty()) {
        const std::wstring w = widen(data.text);
        if (HGLOBAL h = globalCopy(w.c_str(), (w.size() + 1) * sizeof(wchar_t)))
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    } else if (image) {
        // bottom-up 32-bit DIB, understood by every application
        const size_t row = static_cast<size_t>(image->width) * 4;
        Bytes dib(sizeof(BITMAPINFOHEADER) + row * image->height);
        auto head = reinterpret_cast<BITMAPINFOHEADER*>(dib.data());
        *head = {};
        head->biSize = sizeof *head;
        head->biWidth = image->width;
        head->biHeight = image->height;
        head->biPlanes = 1;
        head->biBitCount = 32;
        for (int y = 0; y < image->height; ++y)
            memcpy(dib.data() + sizeof *head + row * y, image->bgra.data() + row * (image->height - 1 - y), row);
        if (HGLOBAL h = globalCopy(dib.data(), dib.size()))
            if (!SetClipboardData(CF_DIB, h)) GlobalFree(h);
    }
    CloseClipboard();
    ownSequence_ = GetClipboardSequenceNumber();
}

}  // namespace fd::input
