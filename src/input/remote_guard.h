// Knows whether somebody is controlling this computer from remote, and whether the latest key
// or button press came from the person sitting at it or was injected by software. The
// interface uses this to keep security settings and permissions for the owner.
#pragma once
#include <cstdint>
#include <mutex>
#include <optional>

#include "core/util.h"

namespace fd::input {

// Held by an incoming session while its viewer may use mouse and keyboard.
class RemoteControlScope {
public:
    RemoteControlScope();
    ~RemoteControlScope();
    RemoteControlScope(const RemoteControlScope&) = delete;
    RemoteControlScope& operator=(const RemoteControlScope&) = delete;
};

// Whether the person at this computer is using the mouse, judged from what its own devices
// do. While they are, and until the mouse has rested for kHoldMs, they have it to
// themselves. Movements and clicks made by programs (the remote viewer included) do not
// count.
// The message number that stands for "the pointer moved" in OwnerMouse::event (that of Windows, WM_MOUSEMOVE,
// on both systems); any other number is a button or the wheel.
inline constexpr UINT kMouseMoveMessage = 0x0200;

class OwnerMouse {
public:
    static constexpr uint64_t kHoldMs = 2000;
    static constexpr int kMinTravel = 3;  // pixels: a sensor trembling on the desk is not use
    // One event of the system pointer: its message and where it takes the pointer. `moved` is how far the
    // device of this event itself went, in pixels, when it tells; else that is taken from the positions.
    void event(bool injected, UINT message, POINT at, uint64_t now, std::optional<int> moved = std::nullopt);
    bool active(uint64_t now) const;
    // Where the owner left the pointer (physical desktop pixels).
    std::optional<POINT> position() const;
    uint64_t lastUse() const;  // when the owner last used it, 0 if not since the watching began
    void reset(std::optional<POINT> pointer);  // where the pointer is as the watching begins

private:
    mutable std::mutex mutex_;
    std::optional<POINT> pointer_, owner_;
    uint64_t used_ = 0, window_ = 0;
    bool ever_ = false;
    int travel_ = 0;
};

// Fed while remote control is active.
OwnerMouse& ownerMouse();

bool remoteControlActive();

// True while remote control is active and the latest key or mouse button press that Windows
// delivered was injected (by the remote viewer, or by any program) rather than typed or
// clicked on this computer's own devices.
bool latestActionInjected();

// True if the window or dialog message being processed right now must be treated as coming
// from the remote operator. Call only while handling that message. Without remote control it
// is true only for input that FeliDesk itself injected; during remote control it is true for
// everything except real devices, which also covers messages posted by other programs.
bool currentMessageIsRemote();

}  // namespace fd::input
