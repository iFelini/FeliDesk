#include "input/keyboard.h"

namespace fd::input {
namespace {

constexpr DWORD kAltGrControlScan = 0x21D;

bool isModifier(DWORD vk) {
    switch (vk) {
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: return true;
        default: return false;
    }
}

// Keys whose meaning depends on the layout: in a shortcut, Ctrl+Z must stay Ctrl+Z even if
// Z sits elsewhere on the other keyboard.
bool namedByCharacter(DWORD vk) {
    return (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || (vk >= VK_OEM_1 && vk <= VK_OEM_3) ||
           (vk >= VK_OEM_4 && vk <= VK_OEM_8) || vk == VK_OEM_102;
}

InputEvent keyEvent(DWORD vk, DWORD scan, bool extended, bool down) {
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::Key);
    // Pause and a few others have no usable scan code: the virtual key is sent instead
    e.scan = vk == VK_PAUSE ? 0 : static_cast<uint16_t>(scan & 0xFF);
    e.vk = static_cast<uint16_t>(vk);
    e.flags = static_cast<uint8_t>((down ? kInputDown : 0) | (extended ? kInputExtended : 0));
    return e;
}

InputEvent released(InputEvent e) {
    e.flags &= static_cast<uint8_t>(~kInputDown);
    return e;
}

InputEvent textEvent(wchar_t unit) {
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::Text);
    e.flags = kInputDown;
    e.data = static_cast<int16_t>(unit);
    return e;
}

}  // namespace

CharMap layoutCharMap(HKL layout, bool keepDeadKeys) {
    return [layout, keepDeadKeys](DWORD vk, DWORD scan, bool shift, bool altGr, bool capsLock, wchar_t* out,
                                  int size) {
        BYTE state[256] = {};
        if (shift) state[VK_SHIFT] = state[VK_LSHIFT] = 0x80;
        if (altGr) state[VK_CONTROL] = state[VK_LCONTROL] = state[VK_MENU] = state[VK_RMENU] = 0x80;
        if (capsLock) state[VK_CAPITAL] = 0x01;
        // flag 4: leave the dead key buffer of Windows alone
        return ToUnicodeEx(vk, scan, state, out, size, keepDeadKeys ? 0 : 4, layout);
    };
}

uint32_t layoutId(HKL layout) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(layout)); }

uint32_t foregroundLayout() {
    const HWND front = GetForegroundWindow();
    if (!front) return 0;
    const DWORD thread = GetWindowThreadProcessId(front, nullptr);
    // console windows answer nothing: the caller keeps what it knew
    return thread ? layoutId(GetKeyboardLayout(thread)) : 0;
}

bool KeyboardSender::shiftHeld() const {
    return modifiers_.contains(VK_SHIFT) || modifiers_.contains(VK_LSHIFT) || modifiers_.contains(VK_RSHIFT);
}
bool KeyboardSender::controlHeld() const {
    return modifiers_.contains(VK_CONTROL) || modifiers_.contains(VK_LCONTROL) || modifiers_.contains(VK_RCONTROL);
}
bool KeyboardSender::altHeld() const {
    return modifiers_.contains(VK_MENU) || modifiers_.contains(VK_LMENU) || modifiers_.contains(VK_RMENU);
}

void KeyboardSender::reset() {
    sent_.clear();
    modifiers_.clear();
    fakeControl_ = altGr_ = altGrSent_ = false;
}

KeyResult KeyboardSender::key(const LocalKey& k, const CharMap& map, bool characters) {
    KeyResult result;
    // The lock keys belong to this keyboard when it decides which characters are typed.
    if (characters && (k.vk == VK_CAPITAL || k.vk == VK_NUMLOCK) && !sent_.contains(k.vk)) {
        result.consume = false;
        return result;
    }
    // Text already: typed by the on-screen keyboard and similar tools.
    if (k.vk == VK_PACKET) {
        if (k.down) result.events.push_back(textEvent(static_cast<wchar_t>(k.scan)));
        return result;
    }
    // AltGr arrives as a made-up Ctrl followed by right Alt. It is held back: it only serves
    // to choose a character, and travels as keys only if a key without one follows.
    if (k.vk == VK_LCONTROL && k.scan == kAltGrControlScan && (characters || (!k.down && fakeControl_))) {
        fakeControl_ = k.down;
        return result;
    }
    if (k.vk == VK_RMENU && (characters ? fakeControl_ || altGr_ : altGr_)) {
        altGr_ = k.down;
        if (!k.down && altGrSent_) {
            result.events.push_back(keyEvent(VK_RMENU, 0x38, true, false));
            altGrSent_ = false;
        }
        return result;
    }

    if (!k.down) {
        modifiers_.erase(k.vk);
        auto it = sent_.find(k.vk);
        if (it == sent_.end()) {
            result.consume = false;  // pressed before forwarding began: Windows gets the release
            return result;
        }
        result.events = std::move(it->second);
        sent_.erase(it);
        return result;
    }

    InputEvent event = keyEvent(k.vk, k.scan, k.extended, true);
    if (isModifier(k.vk)) {
        modifiers_.insert(k.vk);
    } else if (characters) {
        const bool windows = modifiers_.contains(VK_LWIN) || modifiers_.contains(VK_RWIN);
        const bool shortcut = controlHeld() || altHeld() || windows;
        if (!shortcut) {
            wchar_t text[8] = {};
            const int n = map(k.vk, k.scan, shiftHeld() || k.shift, altGr_, k.capsLock, text, 8);
            if (n < 0) {  // dead key: the accent shows up with the next one
                sent_[k.vk] = {};
                return result;
            }
            bool printable = n > 0;
            for (int i = 0; i < n && i < 8; ++i) printable = printable && text[i] >= 32 && text[i] != 127;
            if (printable) {
                for (int i = 0; i < n && i < 8; ++i) result.events.push_back(textEvent(text[i]));
                sent_[k.vk] = {};
                return result;
            }
        }
        if (altGr_ && !altGrSent_) {
            result.events.push_back(keyEvent(VK_RMENU, 0x38, true, true));
            altGrSent_ = true;
        }
        if (shortcut && namedByCharacter(k.vk)) event.scan = 0;
    }
    result.events.push_back(event);
    sent_[k.vk] = {released(event)};
    return result;
}

}  // namespace fd::input
