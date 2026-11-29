// Knows whether somebody is controlling this computer from remote, and whether the latest key
// or button press came from the person sitting at it or was injected by software. The
// interface and the power protection use this to keep some actions for the owner.
#pragma once
#include <windows.h>

namespace fd::input {

// Held by an incoming session while its viewer may use mouse and keyboard.
class RemoteControlScope {
public:
    RemoteControlScope();
    ~RemoteControlScope();
    RemoteControlScope(const RemoteControlScope&) = delete;
    RemoteControlScope& operator=(const RemoteControlScope&) = delete;
};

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
