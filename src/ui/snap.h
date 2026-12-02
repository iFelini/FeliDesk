// Moving the floating bars: never outside their area, and drawn to its edges.
#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include "ui/uicompat.h"
#endif

namespace fd::ui {

// Along one axis, where something `size` long goes when dragged to `wanted` inside
// [from, to]: at least `margin` away from the ends, and exactly there when it comes within
// `snap` of them.
float snapAxis(float wanted, float size, float from, float to, float snap, float margin);

// The same for a window inside a screen's work area.
RECT snapInside(RECT window, const RECT& area, int snap, int margin);

// Whether a drag has pushed far enough beyond `screen` to take the window to another one;
// until then it stays against the edge.
bool pushedThrough(POINT pointer, const RECT& screen, int force);

}  // namespace fd::ui
