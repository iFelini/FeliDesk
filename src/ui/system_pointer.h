// The pointer of the controlled computer while somebody may control it: it wears FeliDesk's
// arrow in the colour of whoever uses it, bright while it moves and faded while it rests.
// Windows always draws its pointer above every window, so the only way to put ours there is to
// replace the pointers of the system, which come back as they were when the session ends.
#pragma once
#include <vector>

#include "core/util.h"
#include "video/capture.h"

namespace fd::ui {

inline constexpr float kFadedPointer = 0.45f;  // a pointer nobody is using

// Which of the two uses the pointer of this computer, and whether right now. The times are
// those of their latest use, 0 if never.
struct PointerUse {
    bool viewer = false;
    bool moving = false;
};
PointerUse pointerUse(uint64_t now, uint64_t ownerUsed, uint64_t viewerUsed);

// FeliDesk's arrow as a pointer picture `size` pixels wide, its tip on the hot spot.
video::CursorState arrowShape(uint32_t fill, uint32_t outline, int size);

// Any other pointer of the system in a colour, keeping a dark or light edge so that it can be
// seen on every background.
video::CursorState colouredShape(const video::CursorState& shape, uint32_t rgb);

// A Windows cursor from a picture; the caller destroys it.
HCURSOR makeCursor(const video::CursorState& shape);

class SystemPointer {
public:
    // Only the application turns this on, so that nothing else (the tests above all) changes
    // the pointer of the computer it runs on. `marker` is a file that exists while the pointer
    // is changed: found at start, a previous run ended badly and the pointer is put back.
    void enable(const fs::path& marker);
    // True if the pointer now looks like this.
    bool wear(uint32_t colour, bool bright);
    void takeOff();
    bool worn() const { return worn_; }

private:
    bool enabled_ = false, worn_ = false, bright_ = false;
    uint32_t colour_ = 0;
    fs::path marker_;
    std::vector<std::pair<unsigned, video::CursorState>> originals_;  // by system cursor number
};

SystemPointer& systemPointer();

}  // namespace fd::ui
