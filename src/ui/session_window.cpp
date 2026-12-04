#include "ui/session_window.h"

#include <knownfolders.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <thread>

#include "core/image.h"
#include "core/log.h"
#include "input/injector.h"
#include "input/remote_guard.h"
#include "ui/app.h"
#include "ui/snap.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

namespace {
constexpr UINT kFrame = WM_APP + 20;
constexpr UINT kCursor = WM_APP + 21;
constexpr UINT kFullscreenKey = WM_APP + 22;
SessionWindow* gKeyboardTarget = nullptr;
}  // namespace

SessionWindow::SessionWindow(std::shared_ptr<ViewerSession> session) : session_(std::move(session)) {
    vsync_ = false;  // show frames as soon as they are decoded
}

SessionWindow::~SessionWindow() {
    detach();
    if (cursor_) DestroyIcon(cursor_);
}

void SessionWindow::open() {
    WindowOptions o;
    title_ = formatId(session_->peerId()) + L" — FeliDesk";
    o.title = title_;
    o.width = 1280;
    o.height = 800;
    o.minWidth = 720;
    o.minHeight = 480;
    create(o);
    physicalKeys_ = App::get().engine().config().settings().physicalKeys;
    atOnce_ = App::get().engine().config().settings().pictureAtOnce;
    DragAcceptFiles(hwnd_, TRUE);
    attachOutput();
    HWND h = hwnd_;
    session_->setCursorListener([h] { PostMessageW(h, kCursor, 0, 0); });
}

void SessionWindow::attachOutput() {
    GfxCore& core = GfxCore::get();
    deviceGeneration_ = core.generation();
    converter_.reset();
    hurry_.reset();
    hurry_ = std::make_unique<video::GpuHurry>(core.device());
    HWND h = hwnd_;
    auto pending = framePending_;
    session_->receiver().setOutput(core.device(), [h, pending] {
        if (!pending->exchange(true)) PostMessageW(h, kFrame, 0, 0);
    });
}

void SessionWindow::detach() {
    if (detached_) return;
    detached_ = true;
    installKeyboardHook(false);
    session_->setCursorListener(nullptr);
    session_->receiver().clearOutput();
    converter_.reset();
    hurry_.reset();
}

void SessionWindow::refresh() {
    if (!hwnd_ || detached_) return;
    const auto s = session_->snapshot();
    std::wstring title = (s.peerName.empty() ? formatId(s.peerId) : widen(s.peerName)) + L" — FeliDesk";
    if (title != title_) {
        title_ = title;
        SetWindowTextW(hwnd_, title_.c_str());
    }
    if (s.state != ViewerState::Active) installKeyboardHook(false);
    else if (GetForegroundWindow() == hwnd_) installKeyboardHook(true);
    const int unread = session_->unreadChat();
    if (unread > seenUnread_ && GetForegroundWindow() != hwnd_) FlashWindow(hwnd_, TRUE);
    seenUnread_ = unread;
    invalidate();
}

void SessionWindow::onClose() {
    if (remoteInteraction()) {
        ui_.refuse();
        invalidate();
        return;
    }
    const auto session = session_;
    releaseRemoteInput();
    App::get().viewerClosed(session);  // destroys this window after the handler returns
}

bool SessionWindow::drawUnderlay(ID3D11Texture2D* back) {
    if (detached_) return false;
    GfxCore& core = GfxCore::get();
    if (deviceGeneration_ != core.generation()) attachOutput();
    const auto s = session_->snapshot();
    if (s.state != ViewerState::Active && s.state != ViewerState::Reconnecting) return false;
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    const float scale = dpiScale();
    const float panel = panel_ == Panel::None ? 0 : kPanelWidth;
    const float areaW = static_cast<float>(desc.Width) - panel * scale, areaH = static_cast<float>(desc.Height);
    bool drawn = false;
    session_->receiver().withFrame([&](ID3D11Texture2D* frame, int w, int h) {
        if (areaW < 16 || areaH < 16) return;
        const float k = std::min(areaW / w, areaH / h);
        const float vw = std::floor(w * k), vh = std::floor(h * k);
        const float vx = std::floor((areaW - vw) / 2), vy = std::floor((areaH - vh) / 2);
        RECT source{0, 0, w, h};
        RECT target{static_cast<LONG>(vx), static_cast<LONG>(vy), static_cast<LONG>(vx + vw),
                    static_cast<LONG>(vy + vh)};
        video_ = {vx / scale, vy / scale, vw / scale, vh / scale};
        remoteW_ = w;
        remoteH_ = h;
        if (!converter_) converter_ = std::make_unique<video::Converter>(core.device());
        const float bg[4] = {0.055f, 0.050f, 0.070f, 1};
        converter_->toRgb(frame, source, back, target, bg);
        drawn = true;
    });
    return drawn;
}

// What this system draws below the interface: the picture itself is drawn by drawUnderlay.
void SessionWindow::paintVideo(Ui& ui, const ViewerSnapshot& s) {
    const bool live = s.state == ViewerState::Active || s.state == ViewerState::Reconnecting;
    if (!live || remoteW_ == 0) background(ui.c);
}

void SessionWindow::setFullscreen(bool on) {
    if (on == fullscreen_ || !hwnd_) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    if (on) {
        MONITORINFO mi{sizeof mi};
        if (!GetWindowPlacement(hwnd_, &placement_) ||
            !GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi))
            return;
        fullscreen_ = true;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        fullscreen_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    invalidate();
}

void SessionWindow::screenshot() {
    GfxCore& core = GfxCore::get();
    Bitmap image;
    try {
        session_->receiver().withFrame([&](ID3D11Texture2D* frame, int w, int h) {
            const auto& d = core.device();
            auto rgb = video::createTexture(d.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
            auto staging = video::createTexture(d.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0,
                                                D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
            video::Converter converter(d);
            const RECT all{0, 0, w, h};
            const float black[4] = {0, 0, 0, 1};
            converter.toRgb(frame, all, rgb.Get(), all, black);
            d.context->CopyResource(staging.Get(), rgb.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(d.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
            image.width = w;
            image.height = h;
            image.bgra.resize(static_cast<size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y)
                memcpy(image.bgra.data() + static_cast<size_t>(y) * w * 4,
                       static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch,
                       static_cast<size_t>(w) * 4);
            d.context->Unmap(staging.Get(), 0);
            for (size_t i = 3; i < image.bgra.size(); i += 4) image.bgra[i] = 255;
        });
    } catch (const std::exception& e) {
        FD_WARN("screenshot failed: {}", e.what());
    }
    bool saved = false;
    fs::path file;
    if (image.width) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        swprintf_s(name, L"FeliDesk %04u-%02u-%02u %02u.%02u.%02u.png", t.wYear, t.wMonth, t.wDay, t.wHour,
                   t.wMinute, t.wSecond);
        file = uniquePath(knownFolder(FOLDERID_Pictures) / L"FeliDesk" / name);
        saved = savePng(image, file);
    }
    toast_ = saved ? tr(L"Schermata salvata in Immagini\\FeliDesk", L"Screenshot saved to Pictures\\FeliDesk")
                   : tr(L"Impossibile salvare la schermata", L"Could not save the screenshot");
    toastUntil_ = steadyMs() + 2800;
    invalidate();
}

void SessionWindow::sendKeys(const std::vector<UINT>& keys) {
    auto event = [&](UINT vk, bool down) {
        const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::Key);
        e.scan = static_cast<uint16_t>(scan & 0xFF);
        e.vk = static_cast<uint16_t>(vk);
        e.flags = (down ? kInputDown : 0) | ((scan & 0xE000) || vk == VK_LWIN ? kInputExtended : 0);
        session_->sendInput(e);
    };
    for (UINT k : keys) event(k, true);
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) event(*it, false);
}

void SessionWindow::releaseRemoteInput() {
    if (buttonsDown_ || keyboard_.holding()) {
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::ReleaseAll);
        session_->sendInput(e);
    }
    buttonsDown_ = 0;
    keyboard_.reset();
}

bool SessionWindow::overChrome(float x, float y) const {
    return std::any_of(chrome_.begin(), chrome_.end(), [&](const Rect& r) { return r.contains(x, y); });
}

bool SessionWindow::toNormalized(float x, float y, uint16_t& nx, uint16_t& ny, bool clampInside) const {
    if (video_.w < 1 || video_.h < 1 || (!clampInside && !video_.contains(x, y))) return false;
    const float fx = std::clamp((x - video_.x) / video_.w, 0.0f, 1.0f);
    const float fy = std::clamp((y - video_.y) / video_.h, 0.0f, 1.0f);
    nx = static_cast<uint16_t>(fx * 65535 + 0.5f);
    ny = static_cast<uint16_t>(fy * 65535 + 0.5f);
    return true;
}

// Returns true if the mouse message was consumed by the remote computer.
bool SessionWindow::forwardMouse(UINT m, WPARAM w, LPARAM l) {
    if (!session_->canControl() || barHeld_) return false;
    POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    const bool wheel = m == WM_MOUSEWHEEL || m == WM_MOUSEHWHEEL;
    if (wheel) ScreenToClient(hwnd_, &p);
    const float x = p.x / dpiScale(), y = p.y / dpiScale();
    const bool dragging = buttonsDown_ != 0;
    if (!dragging && (overChrome(x, y) || popup_ != Popup::None)) return false;
    InputEvent e{};
    if (!toNormalized(x, y, e.x, e.y, dragging)) return false;
    int button = -1;
    bool down = false;
    switch (m) {
        case WM_MOUSEMOVE: e.type = static_cast<uint8_t>(InputType::MouseMove); break;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: button = 0; down = true; break;
        case WM_LBUTTONUP: button = 0; break;
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: button = 1; down = true; break;
        case WM_RBUTTONUP: button = 1; break;
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: button = 2; down = true; break;
        case WM_MBUTTONUP: button = 2; break;
        case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
            button = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 3 : 4;
            down = true;
            break;
        case WM_XBUTTONUP: button = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 3 : 4; break;
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            e.type = static_cast<uint8_t>(InputType::Wheel);
            e.data = static_cast<int16_t>(GET_WHEEL_DELTA_WPARAM(w));
            e.flags = kInputHasPosition | (m == WM_MOUSEHWHEEL ? kInputHorizontal : 0);
            break;
        default: return false;
    }
    if (button >= 0) {
        // a release without a forwarded press belongs to the local interface
        if (!down && !(buttonsDown_ & (1u << button))) return false;
        e.type = static_cast<uint8_t>(InputType::MouseButton);
        e.data = static_cast<int16_t>(button);
        e.flags = kInputHasPosition | (down ? kInputDown : 0);
        if (down) {
            ui_.clearFocus();
            buttonsDown_ |= 1u << button;
            SetCapture(hwnd_);
        } else {
            buttonsDown_ &= ~(1u << button);
            if (!buttonsDown_) ReleaseCapture();
        }
    }
    session_->sendInput(e);
    return true;
}

void SessionWindow::installKeyboardHook(bool on) {
    if (on && !hook_) {
        gKeyboardTarget = this;
        // the low level hook also catches system keys such as Windows and Alt+Tab
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
    } else if (on) {
        gKeyboardTarget = this;
    } else if (!on && hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
        if (gKeyboardTarget == this) gKeyboardTarget = nullptr;
        releaseRemoteInput();
    }
}

LRESULT CALLBACK SessionWindow::keyboardProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && gKeyboardTarget) {
        const auto& key = *reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
        const bool down = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
        const bool remoteOperator =
            key.dwExtraInfo == fd::input::kInjectedTag ||
            ((key.flags & LLKHF_INJECTED) && fd::input::remoteControlActive());
        if (!remoteOperator && gKeyboardTarget->onRemoteKey(key, down)) return 1;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// Runs inside the system keyboard hook: must stay fast.
bool SessionWindow::onRemoteKey(const KBDLLHOOKSTRUCT& key, bool down) {
    if (!hwnd_ || GetForegroundWindow() != hwnd_) return false;
    const bool ctrl = keyboard_.controlHeld() || GetAsyncKeyState(VK_CONTROL) < 0;
    const bool alt = (key.flags & LLKHF_ALTDOWN) != 0 || keyboard_.altHeld();
    if (key.vkCode == VK_RETURN && ctrl && alt) {
        if (down) PostMessageW(hwnd_, kFullscreenKey, 0, 0);
        return true;
    }
    // typing in the chat or in a popup stays local
    if (ui_.textFocused() || popup_ != Popup::None || !session_->canControl()) return false;
    if (key.vkCode == VK_F12 && ctrl && alt) return false;  // local emergency hotkey
    const HKL mine = GetKeyboardLayout(0);
    const uint32_t theirs = session_->hostLayout();
    // with the same layout keys stay keys, exactly as typed
    const bool characters = !physicalKeys_ && theirs && theirs != input::layoutId(mine);
    input::LocalKey k;
    k.vk = key.vkCode;
    k.scan = key.scanCode;
    k.extended = (key.flags & LLKHF_EXTENDED) != 0;
    k.down = down;
    k.capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    k.shift = GetAsyncKeyState(VK_SHIFT) < 0;
    const input::KeyResult result = keyboard_.key(k, input::layoutCharMap(mine), characters);
    for (const InputEvent& e : result.events) session_->sendInput(e);
    return result.consume;
}

HCURSOR SessionWindow::remoteCursor(const video::CursorState& cursor, bool paused) {
    if (cursor.pixels.empty()) return LoadCursorW(nullptr, IDC_ARROW);
    if (cursor_ && cursor.shapeSerial == cursorSerial_ && paused == cursorPaused_) return cursor_;
    video::CursorState shape = cursor;
    shape.pixels = tintPointer(cursor.pixels, kMyPointer, paused ? kFadedPointer : 1.0f);
    const HCURSOR created = makeCursor(shape);
    if (!created) return LoadCursorW(nullptr, IDC_ARROW);
    if (cursor_) {
        SetCursor(created);
        DestroyIcon(cursor_);
    }
    cursor_ = created;
    cursorSerial_ = cursor.shapeSerial;
    cursorPaused_ = paused;
    return cursor_;
}

LRESULT SessionWindow::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case kFrame:
            *framePending_ = false;
            renderFrame();
            return 0;
        case kCursor: {
            // While controlling, the local pointer already moves by itself: only a new shape
            // needs drawing. Redrawing for every position would take time away from input.
            const video::CursorState cursor = session_->cursor();
            const uint64_t owner = session_->owner().serial;
            if (!session_->canControl() || cursor.shapeSerial != seenShape_ || cursor.visible != seenVisible_ ||
                owner != seenOwner_)
                invalidate();
            seenOwner_ = owner;
            seenShape_ = cursor.shapeSerial;
            seenVisible_ = cursor.visible;
            return 0;
        }
        case kFullscreenKey:
            setFullscreen(!fullscreen_);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(w) != WA_INACTIVE && !detached_)
                installKeyboardHook(session_->canControl());
            else
                installKeyboardHook(false);
            break;
        case WM_KILLFOCUS:
            releaseRemoteInput();
            break;
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            // a click outside an open popup closes it
            if ((m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) && popup_ != Popup::None) {
                const float x = GET_X_LPARAM(l) / dpiScale(), y = GET_Y_LPARAM(l) / dpiScale();
                if (!overChrome(x, y)) {
                    popup_ = Popup::None;
                    invalidate();
                    return 0;
                }
            }
            if (!detached_ && !fd::input::currentMessageIsRemote() && forwardMouse(m, w, l)) {
                if (m != WM_MOUSEWHEEL && m != WM_MOUSEHWHEEL) {
                    // plain movements over the picture change nothing in this window
                    const bool redraw = m != WM_MOUSEMOVE || overChrome(ui_.in.x, ui_.in.y) ||
                                        !video_.contains(ui_.in.x, ui_.in.y);
                    ui_.in.x = GET_X_LPARAM(l) / dpiScale();
                    ui_.in.y = GET_Y_LPARAM(l) / dpiScale();
                    if (redraw) invalidate();
                }
                return m == WM_XBUTTONDOWN || m == WM_XBUTTONUP || m == WM_XBUTTONDBLCLK;
            }
            break;
        }
        case WM_DROPFILES: {
            // sending files from here to a third computer is up to the person at this one
            if (fd::input::latestActionInjected()) {
                DragFinish(reinterpret_cast<HDROP>(w));
                return 0;
            }
            const auto dropped = FilesPanel::droppedFiles(reinterpret_cast<HDROP>(w));
            const auto s = session_->snapshot();
            auto manager = session_->transfers();
            if (panel_ == Panel::Chat) {
                ChatPanel::attach(session_, dropped);
                invalidate();
            } else if (manager && (s.permissions.files || s.permissions.shared) && !dropped.empty()) {
                std::vector<fs::path> paths(dropped.begin(), dropped.end());
                const std::string folder = panel_ == Panel::Files ? files_.uploadTarget(*manager) : std::string();
                std::thread([manager, paths, folder] { manager->sendPaths(paths, false, folder); }).detach();
                panel_ = Panel::Files;
                invalidate();
            }
            return 0;
        }
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
            if (hook_ && session_->canControl()) return 0;
            break;
        case WM_NCDESTROY:
            installKeyboardHook(false);
            break;
    }
    return Window::handle(m, w, l);
}

}  // namespace fd::ui
