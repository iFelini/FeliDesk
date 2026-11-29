// Keeps the remote operator from shutting down, restarting or suspending this computer, while
// the person at the computer keeps every option. Active only while a session with mouse and
// keyboard control runs.
//
//  1. Input: power keys, Win+X, the shell's power buttons and menu entries, the "Shut Down
//     Windows" dialog and power commands typed in Run or search are not injected.
//  2. Privilege: programs started during the session, and command shells already open, lose
//     the Windows shutdown privilege. Windows itself then refuses shutdown, restart, sleep
//     and hibernation from them and from whatever they start, forced or not. The removal
//     lasts as long as those processes: programs opened after the session are unaffected.
//  3. System: a pending timed shutdown is cancelled, and the interface vetoes a shutdown
//     request, when the latest action on the computer was a remote one.
//
// The limits of each layer are described in docs/SICUREZZA.md.
#pragma once
#include <windows.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "input/power_policy.h"
#include "session/protocol.h"

namespace fd::input {

struct PowerGuardOptions {
    // Which processes of this user session may lose the privilege (null: every one the rules
    // select). Tests restrict it to processes they started themselves.
    std::function<bool(DWORD processId)> scope;
    bool cancelShutdowns = true;
};

class PowerGuard {
public:
    explicit PowerGuard(std::function<void()> blocked);
    ~PowerGuard();
    PowerGuard(const PowerGuard&) = delete;
    PowerGuard& operator=(const PowerGuard&) = delete;

    // Whether a remote event may be injected. For a button press, call it after the pointer
    // has been moved to the click position. May take a moment for events aimed at the shell.
    bool allows(const InputEvent& event);

    // Process wide settings used by guards created afterwards.
    static void configure(PowerGuardOptions options);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// True if the process token still holds the privilege needed to shut down or suspend.
// Empty result (false) with `known` false if the token cannot be inspected.
bool holdsShutdownPrivilege(DWORD processId, bool* known = nullptr);
// Removes it for good from that process; false if the process is out of reach.
bool removeShutdownPrivilege(DWORD processId);

}  // namespace fd::input
