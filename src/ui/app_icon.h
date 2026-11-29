// The application icon at exact pixel sizes, and the identity Windows uses to show it in
// notifications and on the taskbar.
#pragma once
#include <windows.h>

#include "core/util.h"

namespace fd::ui {

// Carried by the Start menu shortcut that the installer creates, and by the process.
inline constexpr wchar_t kAppUserModelId[] = L"FeliDesk.RemoteDesktop";

// The icon rendered for `pixels` from the multi-resolution resource. The handle is cached
// and owned here: callers must not destroy it.
HICON appIcon(int pixels);

// Writes the icon at that size as a PNG with transparency into `folder` (for toasts).
// Returns an empty path on failure.
fs::path iconPicture(int pixels, const fs::path& folder);

// Gives a window the small and large icons matching its current scaling.
void setWindowIcons(HWND window);

// Notification headers take their name and picture from the Start menu shortcut with the
// same identity. The identity is adopted only if that shortcut points to this program, and
// the result says whether it was; otherwise (portable copy) Windows derives both from the
// executable. Call before creating windows.
bool adoptShortcutIdentity();

}  // namespace fd::ui
