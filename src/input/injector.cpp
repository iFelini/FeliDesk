#include "input/injector.h"

#include <algorithm>
#include <cmath>

namespace fd::input {
POINT toAbsolute(const RECT& m, const RECT& v, uint16_t x, uint16_t y) {
    const double w = std::max<LONG>(1, m.right - m.left - 1);
    const double h = std::max<LONG>(1, m.bottom - m.top - 1);
    const double px = m.left + x / 65535.0 * w;
    const double py = m.top + y / 65535.0 * h;
    const double vw = std::max<LONG>(1, v.right - v.left);
    const double vh = std::max<LONG>(1, v.bottom - v.top);
    // Windows maps absolute units back with pixel = floor(unit * size / 65536); aim at the
    // middle of the target pixel so rounding never lands on a neighbour.
    // floor(v + 0.5) rounds correctly for the negative coordinates of left-hand monitors too
    return {static_cast<LONG>((std::floor(px + 0.5) - v.left + 0.5) * 65536.0 / vw),
            static_cast<LONG>((std::floor(py + 0.5) - v.top + 0.5) * 65536.0 / vh)};
}

void InputInjector::emit(INPUT* events, UINT count) {
    if (sink_)
        sink_(events, count);
    else
        SendInput(count, events, sizeof(INPUT));
}

void InputInjector::mouse(DWORD flags, DWORD data, LONG dx, LONG dy) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    in.mi.mouseData = data;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwExtraInfo = kInjectedTag;
    emit(&in, 1);
}

void InputInjector::keyboard(uint16_t scan, uint16_t vk, bool extended, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    if (scan) {
        in.ki.wScan = scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE;
    } else {
        // by meaning: Windows picks the key of this computer's layout, with its scan code
        in.ki.wVk = vk;
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xFF);
    }
    if (extended) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!down) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    in.ki.dwExtraInfo = kInjectedTag;
    emit(&in, 1);
}

// Types a character directly, independent of any keyboard layout.
void InputInjector::type(wchar_t unit) {
    if (unit < 32 || unit == 127) return;  // control keys travel as keys
    if (IS_HIGH_SURROGATE(unit)) {
        pendingSurrogate_ = unit;
        return;
    }
    wchar_t units[2] = {unit, 0};
    int count = 1;
    if (IS_LOW_SURROGATE(unit)) {
        if (!pendingSurrogate_) return;
        units[0] = pendingSurrogate_;
        units[1] = unit;
        count = 2;
    }
    pendingSurrogate_ = 0;
    INPUT in[4]{};
    for (int i = 0; i < count * 2; ++i) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki.wScan = units[i % count];
        in[i].ki.dwFlags = KEYEVENTF_UNICODE | (i >= count ? KEYEVENTF_KEYUP : 0);
        in[i].ki.dwExtraInfo = kInjectedTag;
    }
    emit(in, static_cast<UINT>(count * 2));
}

void InputInjector::button(int index, bool down) {
    switch (index) {
        case 0: mouse(down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP); break;
        case 1: mouse(down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP); break;
        case 2: mouse(down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP); break;
        case 3: mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON1); break;
        case 4: mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON2); break;
        default: break;
    }
}

void InputInjector::setMonitor(const RECT& r) {
    std::lock_guard lock(mutex_);
    rect_ = r;
}

void InputInjector::move(uint16_t x, uint16_t y) {
    const DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RECT v{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0};
    v.right = v.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    v.bottom = v.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    const POINT p = toAbsolute(rect_, v, x, y);
    mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0, p.x, p.y);
    if (old) SetThreadDpiAwarenessContext(old);
}

void InputInjector::apply(const InputEvent& e) {
    std::lock_guard lock(mutex_);
    const bool down = (e.flags & kInputDown) != 0;
    switch (static_cast<InputType>(e.type)) {
        case InputType::MouseMove:
            move(e.x, e.y);
            break;
        case InputType::MouseButton: {
            if (e.data < 0 || e.data > 4) return;
            if (e.flags & kInputHasPosition) move(e.x, e.y);
            const unsigned bit = 1u << e.data;
            if (down)
                buttons_ |= bit;
            else
                buttons_ &= ~bit;
            button(e.data, down);
            break;
        }
        case InputType::Wheel:
            if (e.flags & kInputHasPosition) move(e.x, e.y);
            mouse((e.flags & kInputHorizontal) ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL,
                  static_cast<DWORD>(static_cast<int>(std::clamp<int>(e.data, -1200, 1200))));
            break;
        case InputType::Key: {
            if (!e.scan && (!e.vk || e.vk > 254)) return;
            const bool extended = (e.flags & kInputExtended) != 0;
            const uint32_t id = e.scan | (extended ? 1u << 16 : 0) | (static_cast<uint32_t>(e.vk & 0xFF) << 17);
            if (down)
                keys_.insert(id);
            else
                keys_.erase(id);
            keyboard(e.scan, e.vk, extended, down);
            break;
        }
        case InputType::Text:
            if (down) type(static_cast<wchar_t>(static_cast<uint16_t>(e.data)));
            break;
        case InputType::ReleaseAll:
            pendingSurrogate_ = 0;
            for (uint32_t id : keys_)
                keyboard(static_cast<uint16_t>(id), static_cast<uint16_t>(id >> 17), (id >> 16) & 1, false);
            keys_.clear();
            for (int b = 0; b < 5; ++b)
                if (buttons_ & (1u << b)) button(b, false);
            buttons_ = 0;
            break;
    }
}

void InputInjector::releaseButtons() {
    std::lock_guard lock(mutex_);
    for (int b = 0; b < 5; ++b)
        if (buttons_ & (1u << b)) button(b, false);
    buttons_ = 0;
}

bool yieldToOwner(InputEvent& e) {
    switch (static_cast<InputType>(e.type)) {
        case InputType::MouseMove:
        case InputType::Wheel: return true;
        case InputType::MouseButton:
            if (e.flags & kInputDown) return true;
            e.flags &= static_cast<uint8_t>(~kInputHasPosition);
            return false;
        default: return false;  // the keyboard is not concerned
    }
}

void InputInjector::releaseAll() {
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::ReleaseAll);
    apply(e);
}

}  // namespace fd::input
