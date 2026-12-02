// Keys travel between computers as PC keyboard scan codes (set 1, with the "extended" flag for
// the keys that have an E0 prefix), as Windows reports them. Linux names its keys with the
// evdev codes of the kernel (<linux/input-event-codes.h>); this is the table between the two.
#pragma once
#include <cstdint>
#include <optional>

namespace fd::input {

struct ScanKey {
    uint16_t scan = 0;
    bool extended = false;
    bool operator==(const ScanKey&) const = default;
};

// The evdev code (KEY_A = 30 ...) of a key sent as a scan code; 0 if there is no such key.
int scanToEvdev(uint16_t scan, bool extended);
// The other way round: the scan code for an evdev key; nothing for a key the protocol lacks.
std::optional<ScanKey> evdevToScan(int evdev);

// A key sent by meaning only (a Windows virtual-key code, no scan code): the evdev key of the
// same name on a PC keyboard; 0 if there is none.
int virtualKeyToEvdev(uint16_t vk);

}  // namespace fd::input
