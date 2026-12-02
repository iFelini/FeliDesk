// Whose pointer is whose on a screen shared by two people: shared by Windows and Linux.
#pragma once
#include <cstdint>

namespace fd::ui {

inline constexpr float kFadedPointer = 0.45f;  // a pointer nobody is using

// Which of the two uses the pointer of this computer, and whether right now. The times are
// those of their latest use, 0 if never.
struct PointerUse {
    bool viewer = false;
    bool moving = false;
};
PointerUse pointerUse(uint64_t now, uint64_t ownerUsed, uint64_t viewerUsed);

}  // namespace fd::ui
