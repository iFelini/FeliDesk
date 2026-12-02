#include "input/keymap.h"

namespace fd::input {
namespace {

struct Entry {
    int evdev;
    uint16_t scan;
    bool extended;
};

// Keys without the E0 prefix: the scan code and the evdev code are the same number from Esc (1)
// to F12 (88), but for 84 and 85, which no common keyboard has. The 102nd key is 86.
constexpr Entry kExtended[] = {
    {96, 0x1C, true},    // keypad Enter
    {97, 0x1D, true},    // right Ctrl
    {98, 0x35, true},    // keypad /
    {99, 0x37, true},    // Print Screen
    {100, 0x38, true},   // right Alt (AltGr)
    {102, 0x47, true},   // Home
    {103, 0x48, true},   // Up
    {104, 0x49, true},   // Page Up
    {105, 0x4B, true},   // Left
    {106, 0x4D, true},   // Right
    {107, 0x4F, true},   // End
    {108, 0x50, true},   // Down
    {109, 0x51, true},   // Page Down
    {110, 0x52, true},   // Insert
    {111, 0x53, true},   // Delete
    {125, 0x5B, true},   // left Windows key
    {126, 0x5C, true},   // right Windows key
    {127, 0x5D, true},   // menu
    // Windows reports Num Lock as extended and Pause (E1 1D 45) as plain 0x45: the same here
    {69, 0x45, true},    // Num Lock
    {119, 0x45, false},  // Pause
};

constexpr bool plainKey(int code) { return code >= 1 && code <= 88 && code != 84 && code != 85 && code != 69; }

}  // namespace

int scanToEvdev(uint16_t scan, bool extended) {
    for (const Entry& e : kExtended)
        if (e.scan == scan && e.extended == extended) return e.evdev;
    if (!extended && scan != 0x45 && plainKey(scan)) return scan;
    return 0;
}

std::optional<ScanKey> evdevToScan(int evdev) {
    for (const Entry& e : kExtended)
        if (e.evdev == evdev) return ScanKey{e.scan, e.extended};
    if (plainKey(evdev)) return ScanKey{static_cast<uint16_t>(evdev), false};
    return std::nullopt;
}

int virtualKeyToEvdev(uint16_t vk) {
    static constexpr int kLetters[26] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                         49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
    if (vk >= 'A' && vk <= 'Z') return kLetters[vk - 'A'];
    if (vk >= '1' && vk <= '9') return 2 + (vk - '1');
    if (vk == '0') return 11;
    if (vk >= 0x70 && vk <= 0x79) return 59 + (vk - 0x70);  // F1..F10
    if (vk == 0x7A) return 87;                              // F11
    if (vk == 0x7B) return 88;                              // F12
    if (vk >= 0x60 && vk <= 0x69) {                         // keypad 0..9
        static constexpr int kPad[10] = {82, 79, 80, 81, 75, 76, 77, 71, 72, 73};
        return kPad[vk - 0x60];
    }
    switch (vk) {
        case 0x08: return 14;   // Backspace
        case 0x09: return 15;   // Tab
        case 0x0D: return 28;   // Enter
        case 0x10: return 42;   // Shift
        case 0x11: return 29;   // Ctrl
        case 0x12: return 56;   // Alt
        case 0x13: return 119;  // Pause
        case 0x14: return 58;   // Caps Lock
        case 0x1B: return 1;    // Esc
        case 0x20: return 57;   // space
        case 0x21: return 104;  // Page Up
        case 0x22: return 109;  // Page Down
        case 0x23: return 107;  // End
        case 0x24: return 102;  // Home
        case 0x25: return 105;  // Left
        case 0x26: return 103;  // Up
        case 0x27: return 106;  // Right
        case 0x28: return 108;  // Down
        case 0x2C: return 99;   // Print Screen
        case 0x2D: return 110;  // Insert
        case 0x2E: return 111;  // Delete
        case 0x5B: return 125;  // left Windows key
        case 0x5C: return 126;  // right Windows key
        case 0x5D: return 127;  // menu
        case 0x6A: return 55;   // keypad *
        case 0x6B: return 78;   // keypad +
        case 0x6D: return 74;   // keypad -
        case 0x6E: return 83;   // keypad .
        case 0x6F: return 98;   // keypad /
        case 0x90: return 69;   // Num Lock
        case 0x91: return 70;   // Scroll Lock
        case 0xA0: return 42;   // left Shift
        case 0xA1: return 54;   // right Shift
        case 0xA2: return 29;   // left Ctrl
        case 0xA3: return 97;   // right Ctrl
        case 0xA4: return 56;   // left Alt
        case 0xA5: return 100;  // right Alt
        case 0xBA: return 39;   // ;
        case 0xBB: return 13;   // =
        case 0xBC: return 51;   // ,
        case 0xBD: return 12;   // -
        case 0xBE: return 52;   // .
        case 0xBF: return 53;   // /
        case 0xC0: return 41;   // `
        case 0xDB: return 26;   // [
        case 0xDC: return 43;   // backslash
        case 0xDD: return 27;   // ]
        case 0xDE: return 40;   // '
        default: return 0;
    }
}

}  // namespace fd::input
