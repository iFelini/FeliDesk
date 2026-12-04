#include "ui/pointer_use.h"

#include "input/remote_guard.h"

namespace fd::ui {

PointerUse pointerUse(uint64_t now, uint64_t ownerUsed, uint64_t viewerUsed) {
    constexpr uint64_t rest = input::OwnerMouse::kHoldMs;
    // while the owner holds the mouse it is theirs, whatever the other one does
    if (ownerUsed && now < ownerUsed + rest) return {false, true};
    if (viewerUsed > ownerUsed) return {true, now < viewerUsed + rest};
    return {false, false};
}

}  // namespace fd::ui
