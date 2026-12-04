// Being controlled on a Wayland desktop. Wayland keeps every program to its own windows; some compositors
// (niri, Sway, Hyprland, others built on wlroots or following it) offer protocols that let a program take the
// picture of the screen (wlr-screencopy) and be a mouse (wlr-virtual-pointer) and a keyboard
// (virtual-keyboard). With them the screen and the input of such a session go through the compositor,
// behind the same x11::Display interface. GNOME and KDE do not offer these protocols.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

#include "x11/x11_display.h"

namespace fd::wayland {

// Whether this is a Wayland session whose screen should be reached through the compositor rather than
// through the X server: WAYLAND_DISPLAY is set and the X server is XWayland (or there is none).
// FELIDESK_BACKEND=wayland or =x11 decides it by hand. Asked once.
bool wanted();

// wanted(), and the compositor offers all that is needed. Asked once.
bool controlSupported();

// Null if the compositor does not offer what is needed.
std::unique_ptr<x11::Display> openDisplay();

// The name of the keyboard layout of the session ("Italian"), empty if it cannot be told: with several
// layouts only the compositor knows which is in use. Asked now and then, not at every call.
std::string sessionLayout();

// When input was last injected through the compositor (steadyMs), 0 if never: during remote control it
// tells the clicks of the remote side from those of the person here, which cannot be told apart.
uint64_t lastInjectedMs();

}  // namespace fd::wayland
