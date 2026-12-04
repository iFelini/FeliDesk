// The Linux side of the keyboard (see keyboard.h; keyboard.cpp is that of Windows).
#include <algorithm>
#include <mutex>

#include "core/util.h"
#include "input/keyboard.h"
#include "input/keymap.h"
#include "wayland/wayland_display.h"
#include "x11/x11_display.h"

// Xlib last: its macros must not reach the headers above
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

namespace fd::input {

uint32_t layoutIdOf(std::string_view name) {
    static constexpr struct {
        std::string_view name;
        uint32_t id;
    } kAsWindows[] = {
        {"English (US)", 0x04090409},        {"English (UK)", 0x08090809}, {"Italian", 0x04100410},
        {"French", 0x040C040C},              {"German", 0x04070407},       {"Spanish", 0x040A0C0A},
        {"Portuguese (Brazil)", 0x04160416}, {"Portuguese", 0x08160816},   {"Russian", 0x04190419},
    };
    if (name.empty()) return 0;
    for (const auto& known : kAsWindows)
        if (known.name == name) return known.id;
    uint32_t hash = 2166136261u;
    for (const char c : name) hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    // the low half is the language in a Windows identifier, and none is 0
    return std::max<uint32_t>(1, hash >> 16) << 16;
}

uint32_t serverLayoutId(void* display) {
    auto* x = static_cast<::Display*>(display);
    if (!x) return 0;
    XkbStateRec state{};
    if (XkbGetState(x, XkbUseCoreKbd, &state) != Success) return 0;
    XkbDescPtr keyboard = XkbAllocKeyboard();
    if (!keyboard) return 0;
    uint32_t id = 0;
    if (XkbGetNames(x, XkbGroupNamesMask, keyboard) == Success && keyboard->names && state.group < XkbNumKbdGroups &&
        keyboard->names->groups[state.group]) {
        if (char* name = XGetAtomName(x, keyboard->names->groups[state.group])) {
            id = layoutIdOf(name);
            XFree(name);
        }
    }
    XkbFreeKeyboard(keyboard, XkbAllComponentsMask, True);
    return id;
}

uint32_t foregroundLayout() {
    if (wayland::wanted()) return layoutIdOf(wayland::sessionLayout());
    static std::mutex mutex;
    static ::Display* d = nullptr;  // one connection, kept: asked every second of a session
    std::lock_guard lock(mutex);
    if (!d) {
        x11::initThreads();
        d = XOpenDisplay(nullptr);
    }
    return serverLayoutId(d);
}

namespace {

InputEvent keyEvent(uint16_t scan, bool extended, uint16_t vk) {
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::Key);
    e.scan = scan;
    e.vk = vk;
    e.flags = static_cast<uint8_t>(kInputDown | (extended ? kInputExtended : 0));
    return e;
}

InputEvent released(InputEvent e) {
    e.flags = static_cast<uint8_t>(e.flags & ~kInputDown);
    return e;
}

// What the keys that write nothing are on a PC keyboard: by what they mean here, so that a key given
// another use by this computer's settings (Caps Lock as Escape) is that other key over there too
bool special(unsigned long sym, ScanKey& out) {
    switch (sym) {
        case XK_Shift_L: out = {0x2A, false}; return true;
        case XK_Shift_R: out = {0x36, false}; return true;
        case XK_Control_L: out = {0x1D, false}; return true;
        case XK_Control_R: out = {0x1D, true}; return true;
        case XK_Alt_L: case XK_Meta_L: out = {0x38, false}; return true;
        case XK_Alt_R: case XK_Meta_R: out = {0x38, true}; return true;
        case XK_Super_L: case XK_Hyper_L: out = {0x5B, true}; return true;
        case XK_Super_R: case XK_Hyper_R: out = {0x5C, true}; return true;
        case XK_Menu: out = {0x5D, true}; return true;
        case XK_Return: out = {0x1C, false}; return true;
        case XK_KP_Enter: out = {0x1C, true}; return true;
        case XK_Tab: case XK_ISO_Left_Tab: out = {0x0F, false}; return true;
        case XK_BackSpace: out = {0x0E, false}; return true;
        case XK_Escape: out = {0x01, false}; return true;
        case XK_space: out = {0x39, false}; return true;
        case XK_Home: case XK_KP_Home: out = {0x47, true}; return true;
        case XK_Up: case XK_KP_Up: out = {0x48, true}; return true;
        case XK_Prior: case XK_KP_Prior: out = {0x49, true}; return true;
        case XK_Left: case XK_KP_Left: out = {0x4B, true}; return true;
        case XK_Right: case XK_KP_Right: out = {0x4D, true}; return true;
        case XK_End: case XK_KP_End: out = {0x4F, true}; return true;
        case XK_Down: case XK_KP_Down: out = {0x50, true}; return true;
        case XK_Next: case XK_KP_Next: out = {0x51, true}; return true;
        case XK_Insert: case XK_KP_Insert: out = {0x52, true}; return true;
        case XK_Delete: case XK_KP_Delete: out = {0x53, true}; return true;
        case XK_KP_Begin: out = {0x4C, false}; return true;
        case XK_Print: case XK_Sys_Req: out = {0x37, true}; return true;
        case XK_Scroll_Lock: out = {0x46, false}; return true;
        case XK_Pause: case XK_Break: out = {0x45, false}; return true;
        case XK_F11: out = {0x57, false}; return true;
        case XK_F12: out = {0x58, false}; return true;
        default: break;
    }
    if (sym >= XK_F1 && sym <= XK_F10) {
        out = {static_cast<uint16_t>(0x3B + (sym - XK_F1)), false};
        return true;
    }
    return false;
}

bool keypad(unsigned long sym) { return sym >= XK_KP_Space && sym <= XK_KP_9; }

// The text as events, one UTF-16 unit each; nothing if it holds a control character
std::vector<InputEvent> textEvents(const std::string& text) {
    std::vector<InputEvent> out;
    const std::wstring wide = widen(text);
    for (const wchar_t c : wide)
        if (c < 32 || c == 127) return {};
    auto add = [&](char16_t unit) {
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::Text);
        e.flags = kInputDown;
        e.data = static_cast<int16_t>(unit);
        out.push_back(e);
    };
    for (const wchar_t c : wide) {
        const char32_t v = static_cast<char32_t>(c);
        if (v > 0xFFFF) {
            add(static_cast<char16_t>(0xD800 + ((v - 0x10000) >> 10)));
            add(static_cast<char16_t>(0xDC00 + ((v - 0x10000) & 0x3FF)));
        } else {
            add(static_cast<char16_t>(v));
        }
    }
    return out;
}

// The key of a shortcut by what is written on it here: 0 where its place says it as well
uint16_t shortcutKey(const LocalKey& k) {
    for (const unsigned long sym : {k.meaning, k.latin})
        if (sym >= XK_a && sym <= XK_z) return static_cast<uint16_t>('A' + (sym - XK_a));
    // the row of the digits keeps its numbers also where they are typed with Shift (French keyboards)
    const int evdev = static_cast<int>(k.keycode) - 8;
    if (evdev >= 2 && evdev <= 11) return static_cast<uint16_t>(evdev == 11 ? '0' : '1' + (evdev - 2));
    switch (k.meaning) {
        case XK_plus: case XK_equal: return 0xBB;
        case XK_comma: return 0xBC;
        case XK_minus: return 0xBD;
        case XK_period: return 0xBE;
        default: return 0;
    }
}

}  // namespace

LocalKey describeKey(void* event) {
    XKeyEvent& e = *static_cast<XKeyEvent*>(event);
    LocalKey k;
    k.keycode = e.keycode;
    k.shortcut = (e.state & (ControlMask | Mod1Mask | Mod4Mask)) != 0;
    k.altGr = (e.state & Mod5Mask) != 0;
    if (!e.keycode) return k;
    const KeyCode code = static_cast<KeyCode>(e.keycode);
    k.meaning = XkbKeycodeToKeysym(e.display, code, static_cast<int>(XkbGroupForCoreState(e.state)), 0);
    if (k.meaning == NoSymbol) k.meaning = XkbKeycodeToKeysym(e.display, code, 0, 0);
    // with a keyboard of another script (Russian ...) the shortcuts are the letters of its Latin layout
    for (int group = 0; group < XkbNumKbdGroups && !k.latin; ++group) {
        const KeySym s = XkbKeycodeToKeysym(e.display, code, group, 0);
        if (s >= XK_a && s <= XK_z) k.latin = s;
    }
    XKeyEvent copy = e;
    char buf[16];
    KeySym typed = NoSymbol;
    XLookupString(&copy, buf, sizeof buf, &typed, nullptr);
    k.typed = typed;
    return k;
}

std::string writtenText(void* inputContext, void* event) {
    XKeyEvent& e = *static_cast<XKeyEvent*>(event);
    if (e.type != KeyPress) return {};
    char buf[64];
    KeySym sym = NoSymbol;
    if (inputContext) {
        Status status = 0;
        const int length = Xutf8LookupString(static_cast<XIC>(inputContext), &e, buf, sizeof buf, &sym, &status);
        if (length <= 0 || (status != XLookupChars && status != XLookupBoth)) return {};
        return std::string(buf, static_cast<size_t>(length));
    }
    // no input method (a locale the X library does not know): the character of the key itself
    XLookupString(&e, buf, sizeof buf, &sym, nullptr);
    char32_t c = 0;
    if ((sym >= 0x20 && sym <= 0x7E) || (sym >= 0xA0 && sym <= 0xFF)) c = static_cast<char32_t>(sym);
    else if (sym >= 0x01000000 && sym <= 0x0110FFFF) c = static_cast<char32_t>(sym - 0x01000000);
    else if (sym == XK_EuroSign) c = 0x20AC;
    return c ? narrow(std::wstring(1, static_cast<wchar_t>(c))) : std::string();
}

std::vector<InputEvent> KeyboardSender::press(const LocalKey& k, bool positions) {
    // a character composed here: only what it writes can travel
    if (!k.keycode) return textEvents(k.text);
    const auto place = evdevToScan(static_cast<int>(k.keycode) - 8);
    std::vector<InputEvent> out;
    auto hold = [&](InputEvent e) {
        // a key without a character, with AltGr held back: AltGr goes first
        if (!positions && k.altGr && altGr_ && altGr_ != k.keycode && !held_.contains(altGr_)) {
            const InputEvent right = keyEvent(0x38, true, 0xA5);
            held_[altGr_] = released(right);
            out.push_back(right);
        }
        held_[k.keycode] = released(e);
        out.push_back(e);
        return out;
    };
    if (positions) return place ? hold(keyEvent(place->scan, place->extended, 0)) : textEvents(k.text);

    // the locks are this keyboard's: they already show in what it writes
    if (k.meaning == XK_Caps_Lock || k.meaning == XK_Num_Lock || k.meaning == XK_Shift_Lock) return {};
    if (k.meaning == XK_ISO_Level3_Shift || k.meaning == XK_Mode_switch) {
        altGr_ = k.keycode;
        return {};
    }
    ScanKey scan;
    if (keypad(k.meaning) || keypad(k.typed)) {
        // Num Lock here decides: digits and signs, or the movements
        if (keypad(k.typed) && special(k.typed, scan) && k.typed != XK_KP_Enter) return hold(keyEvent(scan.scan, scan.extended, 0));
        if (k.typed != XK_KP_Enter && !k.shortcut) {
            if (auto text = textEvents(k.text); !text.empty()) return text;
        }
        if (k.typed == XK_KP_Enter || k.meaning == XK_KP_Enter) return hold(keyEvent(0x1C, true, 0));
        return place ? hold(keyEvent(place->scan, place->extended, 0)) : out;
    }
    if (special(k.meaning, scan)) {
        // the space bar writes something else now and then (with AltGr, or after a dead key)
        if (k.meaning == XK_space && !k.shortcut && !k.text.empty() && k.text != " ") return textEvents(k.text);
        return hold(keyEvent(scan.scan, scan.extended, 0));
    }
    if (!k.shortcut) {
        if (auto text = textEvents(k.text); !text.empty()) return text;
        // a dead key, or one that writes nothing here: nothing if it is a dead key, else as it is
        if (k.meaning >= XK_dead_grave && k.meaning <= XK_dead_greek) return {};
    } else if (const uint16_t vk = shortcutKey(k)) {
        return hold(keyEvent(0, false, vk));
    }
    return place ? hold(keyEvent(place->scan, place->extended, 0)) : out;
}

std::vector<InputEvent> KeyboardSender::release(unsigned keycode) {
    if (keycode == altGr_) altGr_ = 0;
    const auto it = held_.find(keycode);
    if (it == held_.end()) return {};
    const InputEvent e = it->second;
    held_.erase(it);
    return {e};
}

}  // namespace fd::input
