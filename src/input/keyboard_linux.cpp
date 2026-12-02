#include "input/keyboard.h"

namespace fd::input {

// The keyboard layout of the focused program is not something an X11 session can be asked for
// (each program has its own idea, and the Wayland ones none that can be seen): "unknown".
uint32_t foregroundLayout() { return 0; }

}  // namespace fd::input
