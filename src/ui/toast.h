// Windows notifications with our own high resolution picture.
//
// The classic tray balloon cannot be relied on for this: depending on where the program
// is stored, Windows ignores the picture it is given and shrinks the 256 px program icon
// without proper filtering. Toasts show exactly the image supplied, but Windows displays
// them only for programs with a Start menu shortcut (the installed edition).
#pragma once
#include <functional>
#include <string>

#include "core/util.h"

namespace fd::ui {

// Shows a notification under the identity kAppUserModelId. `activated` runs on a system
// thread when the user clicks it. Returns false if toasts cannot be used.
bool showToast(const std::wstring& title, const std::wstring& text, const fs::path& picture,
               std::function<void()> activated);
// Removes this program's notifications, which could no longer react once it has quit.
void clearToasts();

}  // namespace fd::ui
