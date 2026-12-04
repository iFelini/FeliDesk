// The automatic keyboard. With the same layout on both computers keys travel as keys. With
// different layouts, the computer in front of the user works out which character each key
// writes there and sends the character, so nothing has to be installed or switched on the
// controlled computer. Shortcuts and special keys remain keys.
#pragma once
#ifndef _WIN32
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "session/protocol.h"

namespace fd::input {

// A keyboard layout as an identifier two computers can compare, from its XKB name ("Italian"): for the
// common ones the number Windows gives the same keyboard, so that a Windows computer with that layout keeps
// sending keys; for the others one made from the name, which no Windows layout has. 0 for no name.
uint32_t layoutIdOf(std::string_view name);
// The layout in use on an X server (an Xlib Display*), as layoutIdOf; 0 if it cannot be told.
uint32_t serverLayoutId(void* display);
// The layout in use on this computer, for the other one to know; 0 if it cannot be told (Wayland with
// several layouts: only the compositor knows which is in use).
uint32_t foregroundLayout();

// A key of the keyboard here, with what the X server says of it
struct LocalKey {
    unsigned keycode = 0;       // of the X server; 0 for a character composed from a dead key and the next
    bool shortcut = false;      // Ctrl, Alt or Super held
    bool altGr = false;         // AltGr held
    unsigned long meaning = 0;  // the keysym of the key alone, without Shift, in the layout in use
    unsigned long latin = 0;    // a Latin letter the key writes in another layout of this keyboard, 0
    unsigned long typed = 0;    // the keysym as typed (with Shift, Num Lock ...)
    std::string text;           // what it writes, UTF-8, with the dead keys before it taken in
};

// What the X server says of a key event (an Xlib XKeyEvent*): all of LocalKey but the text.
LocalKey describeKey(void* event);
// What a key press writes, UTF-8: through the input method of the window (an Xlib XIC), which takes in the
// dead keys before it; without one (null), the character of the key itself.
std::string writtenText(void* inputContext, void* event);

// Turns the keys of the keyboard here into what to send, and remembers what must be released over there.
// With `positions` every key travels as a key, in its place on the keyboard, and is read with the layout of
// the other computer: right when the layouts are the same, and for games. Without, each computer keeps its
// layout: what is written here travels as characters, shortcuts as the letter that is on the key here, and
// the keys that write nothing as themselves. User interface thread only.
class KeyboardSender {
public:
    std::vector<InputEvent> press(const LocalKey& key, bool positions);
    std::vector<InputEvent> release(unsigned keycode);  // empty if nothing of it is held over there
    // The keys held over there, by keycode here, with what releases each
    const std::map<unsigned, InputEvent>& held() const { return held_; }
    void reset() { held_.clear(), altGr_ = 0; }

private:
    std::map<unsigned, InputEvent> held_;
    unsigned altGr_ = 0;  // the key of AltGr, not sent: it only chooses a character, unless a key without one follows
};

}  // namespace fd::input
#else
#include <windows.h>

#include <functional>
#include <map>
#include <set>
#include <vector>

#include "session/protocol.h"

namespace fd::input {

// What a layout writes for a key in a modifier state, as ToUnicodeEx reports it: the number
// of UTF-16 units, 0 for none, negative for a dead key waiting for the next one.
using CharMap = std::function<int(DWORD vk, DWORD scan, bool shift, bool altGr, bool capsLock, wchar_t* out, int size)>;

// A real layout. With `keepDeadKeys` accents compose across calls, as when typing.
CharMap layoutCharMap(HKL layout, bool keepDeadKeys = true);

// Identifier of a layout that means the same on every computer.
uint32_t layoutId(HKL layout);
// Layout of the program in front on this computer; 0 if it cannot be told.
uint32_t foregroundLayout();

struct LocalKey {
    DWORD vk = 0;
    DWORD scan = 0;
    bool extended = false;
    bool down = false;
    bool capsLock = false;  // state of this keyboard
    bool shift = false;     // already held before keys were being forwarded
};

struct KeyResult {
    bool consume = true;  // false: this computer should see the key as well
    std::vector<InputEvent> events;
};

// Turns the key events of the local keyboard into what to send. User interface thread only.
class KeyboardSender {
public:
    // `characters`: the layouts differ, so send what is written rather than which key.
    KeyResult key(const LocalKey& key, const CharMap& map, bool characters);
    bool holding() const { return !sent_.empty() || altGrSent_; }
    bool controlHeld() const;
    bool altHeld() const;
    void reset();

private:
    bool shiftHeld() const;
    std::map<DWORD, std::vector<InputEvent>> sent_;  // by local key: what releases it
    std::set<DWORD> modifiers_;
    bool fakeControl_ = false;  // the Ctrl that Windows adds in front of AltGr
    bool altGr_ = false, altGrSent_ = false;
};

}  // namespace fd::input
#endif  // _WIN32
