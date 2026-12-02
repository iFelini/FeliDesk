// The automatic keyboard. With the same layout on both computers keys travel as keys. With
// different layouts, the computer in front of the user works out which character each key
// writes there and sends the character, so nothing has to be installed or switched on the
// controlled computer. Shortcuts and special keys remain keys.
#pragma once
#ifndef _WIN32
#include <cstdint>

namespace fd::input {
// The layout of the program in front, as an identifier that means the same on every computer;
// 0 if it cannot be told. On Linux it cannot: the viewer then sends keys, not characters.
uint32_t foregroundLayout();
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
