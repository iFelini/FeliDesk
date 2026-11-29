#include "ui/snap.h"

#include <algorithm>
#include <cmath>

namespace fd::ui {

float snapAxis(float wanted, float size, float from, float to, float snap, float margin) {
    const float low = from + margin, high = to - margin - size;
    if (high <= low) return from + (to - from - size) / 2;  // hardly fits: in the middle
    const float at = std::clamp(wanted, low, high);
    if (at - low <= snap) return low;
    if (high - at <= snap) return high;
    return at;
}

RECT snapInside(RECT r, const RECT& area, int snap, int margin) {
    const LONG w = r.right - r.left, h = r.bottom - r.top;
    auto axis = [&](LONG wanted, LONG size, LONG from, LONG to) {
        return static_cast<LONG>(std::lround(snapAxis(static_cast<float>(wanted), static_cast<float>(size),
                                                      static_cast<float>(from), static_cast<float>(to),
                                                      static_cast<float>(snap), static_cast<float>(margin))));
    };
    r.left = axis(r.left, w, area.left, area.right);
    r.top = axis(r.top, h, area.top, area.bottom);
    r.right = r.left + w;
    r.bottom = r.top + h;
    return r;
}

bool pushedThrough(POINT p, const RECT& screen, int force) {
    return p.x < screen.left - force || p.x >= screen.right + force || p.y < screen.top - force ||
           p.y >= screen.bottom + force;
}

}  // namespace fd::ui
