#include "ui/window.h"

#include <dwmapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>

#include "core/log.h"
#include "input/injector.h"
#include "input/remote_guard.h"
#include "ui/app_icon.h"

namespace fd::ui {

namespace {
constexpr wchar_t kClass[] = L"FeliDeskWindow";
constexpr UINT_PTR kAnimationTimer = 7;

void registerClass() {
    static const bool done = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT { return DefWindowProcW(h, m, w, l); };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        return RegisterClassExW(&wc) != 0;
    }();
    (void)done;
}

float scaleFor(HWND hwnd) { return GetDpiForWindow(hwnd) / 96.0f; }
}  // namespace

Window::~Window() { destroy(); }

// Records where an action comes from before the interface reacts to it.
void Window::noteOrigin(UINT m) {
    bool remote;
    switch (m) {
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: case WM_MOUSEWHEEL:
        case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP:
            remote = fd::input::currentMessageIsRemote();
            break;
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            remote = remoteKey_ = fd::input::currentMessageIsRemote();
            break;
        case WM_CHAR:  // produced from the key press before it
            remote = remoteKey_ ||
                     static_cast<ULONG_PTR>(GetMessageExtraInfo()) == fd::input::kInjectedTag;
            break;
        default: return;
    }
    remoteAction_ = remote;
    ui_.in.remote |= remote;
}

bool Window::create(const WindowOptions& options) {
    registerClass();
    options_ = options;
    DWORD style = options.resizable ? WS_OVERLAPPEDWINDOW : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX);
    DWORD ex = 0;
    if (options.topmost) ex |= WS_EX_TOPMOST;
    if (options.toolWindow) ex |= WS_EX_TOOLWINDOW;
    if (options.noActivate) ex |= WS_EX_NOACTIVATE;
    if (options.customFrame && !options.resizable) style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    if (options.transparent) {
        style = WS_POPUP;
        ex |= WS_EX_NOREDIRECTIONBITMAP;
    }
    if (options.clickThrough) ex |= WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;

    // centre on the monitor under the cursor, never larger than its work area
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(monitor, &mi);
    hwnd_ = CreateWindowExW(ex, kClass, options.title.c_str(), style, mi.rcWork.left, mi.rcWork.top, 200, 200,
                            options.owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd_) return false;
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Window::proc));

    if (options.clickThrough) SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    if (options.outOfCapture) SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);

    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    const DWM_WINDOW_CORNER_PREFERENCE corners = options.transparent ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
    const COLORREF caption = RGB(0x2F, 0x21, 0x22);
    DwmSetWindowAttribute(hwnd_, DWMWA_CAPTION_COLOR, &caption, sizeof caption);
    if (options.customFrame && !options.transparent) {
        const MARGINS margins{0, 0, 0, 1};
        DwmExtendFrameIntoClientArea(hwnd_, &margins);
    }

    setWindowIcons(hwnd_);
    const float s = scaleFor(hwnd_);
    canvas_.setScale(s);
    canvas_.attach(hwnd_, options.transparent);
    ui_.window = hwnd_;
    RECT r{0, 0, static_cast<LONG>(options.width * s), static_cast<LONG>(options.height * s)};
    if (!options.customFrame) AdjustWindowRectExForDpi(&r, style, FALSE, ex, GetDpiForWindow(hwnd_));
    const int workW = mi.rcWork.right - mi.rcWork.left, workH = mi.rcWork.bottom - mi.rcWork.top;
    const int w = std::min<int>(r.right - r.left, workW), h = std::min<int>(r.bottom - r.top, workH);
    SetWindowPos(hwnd_, nullptr, mi.rcWork.left + (workW - w) / 2, mi.rcWork.top + (workH - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return true;
}

void Window::show(bool activate) {
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    renderFrame();
    if (activate) bringToFront();
}

void Window::bringToFront() {
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    SetForegroundWindow(hwnd_);
}

void Window::destroy() {
    if (!hwnd_) return;
    HWND h = hwnd_;
    hwnd_ = nullptr;
    canvas_.reset();
    SetWindowLongPtrW(h, GWLP_USERDATA, 0);
    DestroyWindow(h);
}

void Window::resizeToDips(float width, float height) {
    const float s = dpiScale();
    RECT r{};
    GetWindowRect(hwnd_, &r);
    const int w = static_cast<int>(width * s), h = static_cast<int>(height * s);
    const int cx = (r.left + r.right) / 2;
    SetWindowPos(hwnd_, nullptr, cx - w / 2, r.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::renderFrame() {
    if (!hwnd_ || inFrame_ || IsIconic(hwnd_) || !IsWindowVisible(hwnd_)) {
        if (inFrame_) invalidate();
        // input that cannot be rendered must not pile up
        if (hwnd_ && !inFrame_) ui_.in.endFrame();
        return;
    }
    inFrame_ = true;
    bool lost = false;
    try {
        ID3D11Texture2D* back = canvas_.prepare();
        const bool underlay = drawUnderlay(back);
        canvas_.begin();
        ui_.beginFrame();
        if (options_.transparent)
            canvas_.clear(Color(0, 0.0f));
        else if (!underlay)
            background(canvas_);
        draw(ui_);
        ui_.endFrame();
        lost = !canvas_.end(vsync_, atOnce_);
    } catch (const std::exception& e) {
        FD_ERROR("rendering failed: {}", e.what());
        canvas_.reset();
        lost = FAILED(GfxCore::get().device().device->GetDeviceRemovedReason());
    }
    ui_.in.endFrame();
    if (lost) {
        try {
            if (FAILED(GfxCore::get().device().device->GetDeviceRemovedReason())) GfxCore::get().recreateDevice();
        } catch (const std::exception& e) {
            FD_ERROR("cannot recreate the graphics device: {}", e.what());
        }
        invalidate();
    }
    inFrame_ = false;
    // actions run outside the frame: they may open dialogs or destroy windows
    auto actions = ui_.takeActions();
    const bool animate = ui_.animating();
    if (hwnd_) {
        if (animate && !timer_) {
            SetTimer(hwnd_, kAnimationTimer, 33, nullptr);
            timer_ = true;
        } else if (!animate && timer_) {
            KillTimer(hwnd_, kAnimationTimer);
            timer_ = false;
        }
        if (!actions.empty()) invalidate();
    }
    for (auto& a : actions) a();  // `this` may be gone after this loop
}

void Window::background(Canvas& c) { c.backdrop(); }

float Window::windowButtons(Ui& ui, const Rect& bar, bool minimize, bool maximize) {
    float x = bar.right() - 14;
    auto place = [&](const char* id, const char* iconPath, std::wstring_view tip, bool danger) {
        x -= 34;
        const Rect r{x, bar.cy() - 17, 34, 34};
        const bool click = ui.iconButton(id, r, iconPath, tip,
                                         danger && ui.hovered(r) ? ButtonKind::Danger : ButtonKind::Ghost);
        x -= 6;
        return click;
    };
    if (place("win.close", icon::kClose, L"", true)) ui.defer([this] { PostMessageW(hwnd_, WM_CLOSE, 0, 0); });
    if (maximize) {
        const bool zoomed = IsZoomed(hwnd_) != 0;
        if (place("win.max", zoomed ? icon::kRestore : icon::kMaximize, L"", false))
            ui.defer([this, zoomed] { ShowWindow(hwnd_, zoomed ? SW_RESTORE : SW_MAXIMIZE); });
    }
    if (minimize && place("win.min", icon::kMinimize, L"", false))
        ui.defer([this] { ShowWindow(hwnd_, SW_MINIMIZE); });
    return bar.right() - x;
}

LRESULT CALLBACK Window::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self || !self->hwnd_) return DefWindowProcW(h, m, w, l);
    try {
        return self->handle(m, w, l);
    } catch (const std::exception& e) {
        FD_ERROR("window message {} failed: {}", m, e.what());
        return DefWindowProcW(h, m, w, l);
    }
}

LRESULT Window::hitTest(LPARAM l) {
    POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    ScreenToClient(hwnd_, &p);
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (options_.resizable && !IsZoomed(hwnd_)) {
        const int border = static_cast<int>(6 * dpiScale());
        const bool left = p.x < border, right = p.x >= rc.right - border;
        const bool top = p.y < border, bottom = p.y >= rc.bottom - border;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
    }
    const float x = p.x / dpiScale(), y = p.y / dpiScale();
    if (y >= 0 && y < options_.titleBar && !ui_.isInteractive(x, y)) return HTCAPTION;
    return HTCLIENT;
}

LRESULT Window::handle(UINT m, WPARAM w, LPARAM l) {
    HWND h = hwnd_;
    noteOrigin(m);
    auto position = [&](LPARAM lp) {
        ui_.in.x = GET_X_LPARAM(lp) / dpiScale();
        ui_.in.y = GET_Y_LPARAM(lp) / dpiScale();
    };
    switch (m) {
        case WM_PAINT:
            ValidateRect(h, nullptr);
            renderFrame();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) renderFrame();
            return 0;
        case WM_TIMER:
            if (w == kAnimationTimer) {
                invalidate();
                return 0;
            }
            break;
        case WM_DPICHANGED: {
            canvas_.setScale(HIWORD(w) / 96.0f);
            setWindowIcons(h);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            invalidate();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto info = reinterpret_cast<MINMAXINFO*>(l);
            const float s = scaleFor(h);
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
            info->ptMinTrackSize.x =
                std::min<LONG>(static_cast<LONG>(options_.minWidth * s), mi.rcWork.right - mi.rcWork.left);
            info->ptMinTrackSize.y =
                std::min<LONG>(static_cast<LONG>(options_.minHeight * s), mi.rcWork.bottom - mi.rcWork.top);
            return 0;
        }
        case WM_NCCALCSIZE:
            if (options_.customFrame && w) {
                auto params = reinterpret_cast<NCCALCSIZE_PARAMS*>(l);
                if (IsZoomed(h)) {
                    // a maximised borderless window would overhang the monitor
                    const UINT dpi = GetDpiForWindow(h);
                    const int fx = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    const int fy = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    InflateRect(&params->rgrc[0], -fx, -fy);
                }
                return 0;
            }
            break;
        case WM_NCHITTEST:
            if (options_.customFrame) return hitTest(l);
            break;
        case WM_NCACTIVATE:
            if (options_.customFrame) return DefWindowProcW(h, m, w, -1);
            break;
        case WM_MOUSEMOVE:
            position(l);
            if (!tracking_) {
                TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
                tracking_ = TrackMouseEvent(&t) != 0;
            }
            invalidate();
            return 0;
        case WM_NCMOUSEMOVE:
        case WM_MOUSELEAVE:
            if (m == WM_MOUSELEAVE) tracking_ = false;
            if (!ui_.in.down) {
                ui_.in.x = ui_.in.y = -10000;
                invalidate();
            }
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            position(l);
            SetCapture(h);
            ui_.in.down = ui_.in.pressed = true;
            ui_.in.doubleClick = m == WM_LBUTTONDBLCLK;
            renderFrame();
            return 0;
        case WM_LBUTTONUP:
            position(l);
            ui_.in.down = false;
            ui_.in.released = true;
            if (GetCapture() == h) ReleaseCapture();
            renderFrame();
            return 0;
        case WM_CAPTURECHANGED:
            if (ui_.in.down && reinterpret_cast<HWND>(l) != h) ui_.in.down = false;
            return 0;
        case WM_MOUSEWHEEL: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(h, &p);
            ui_.in.x = p.x / dpiScale();
            ui_.in.y = p.y / dpiScale();
            ui_.in.wheel = GET_WHEEL_DELTA_WPARAM(w) / static_cast<float>(WHEEL_DELTA);
            renderFrame();
            return 0;
        }
        case WM_KEYDOWN:
            ui_.in.keys.push_back({static_cast<UINT>(w), GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_CONTROL) < 0});
            renderFrame();
            return 0;
        case WM_CHAR:
            // AltGr combinations arrive as characters with Ctrl+Alt set and are valid text
            if (w >= 32 && w != 127) {
                ui_.in.chars += static_cast<wchar_t>(w);
                if (!IS_HIGH_SURROGATE(static_cast<wchar_t>(w))) renderFrame();
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT) {
                SetCursor(ui_.cursor());
                return TRUE;
            }
            break;
        case WM_CLOSE:
            onClose();
            return 0;
        case WM_NCDESTROY:
            hwnd_ = nullptr;
            canvas_.reset();
            onDestroyed();
            return DefWindowProcW(h, m, w, l);
    }
    return DefWindowProcW(h, m, w, l);
}

std::vector<std::wstring> pickFiles(HWND owner, bool folders, bool multiple) {
    std::vector<std::wstring> out;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return out;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    flags |= FOS_FORCEFILESYSTEM | (folders ? FOS_PICKFOLDERS : 0) | (multiple ? FOS_ALLOWMULTISELECT : 0);
    dialog->SetOptions(flags);
    if (FAILED(dialog->Show(owner))) return out;
    ComPtr<IShellItemArray> items;
    if (FAILED(dialog->GetResults(&items))) return out;
    DWORD count = 0;
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            out.emplace_back(path);
        CoTaskMemFree(path);
    }
    return out;
}

}  // namespace fd::ui
