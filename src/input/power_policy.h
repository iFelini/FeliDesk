// Decides what, coming from a remote operator, would shut down, restart or suspend this
// computer. Pure functions: the Windows side is in power_guard.h.
#pragma once
#include <string>
#include <string_view>

#include "session/protocol.h"

namespace fd::input {

// A control of the user interface, as described by UI Automation.
struct UiTarget {
    std::wstring process;       // executable name of the process that owns it
    std::wstring name;          // accessible name (localised)
    std::wstring automationId;  // stable identifier, often empty
};

// Dedicated power keys of a keyboard (sleep, power, wake).
bool isPowerKey(const InputEvent& key);

// Whether the process is part of the Windows shell, where the power commands live.
bool isShellProcess(std::wstring_view executable);

// A button or menu entry of the Windows shell that shuts down, restarts or suspends.
bool isPowerControl(const UiTarget& target);

// The title of the "Shut Down Windows" dialog (Alt+F4 on the desktop).
bool isShutdownDialogTitle(std::wstring_view title);

// A command line, as typed in Run or in the search box, that would turn off or suspend.
bool isPowerCommand(std::wstring_view text);

}  // namespace fd::input
