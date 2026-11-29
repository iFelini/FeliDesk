// The program's shortcuts. They point their picture at a file named after the version, so
// that Windows cannot go on showing an icon it remembers from an older one.
#pragma once
#include "core/util.h"

namespace fd::ui {

// Creates or replaces a shortcut to `target`. Needs COM.
bool createShortcut(const fs::path& link, const fs::path& target, const fs::path& icon);
// Changes only the picture of an existing shortcut, and only if it points to `target`
// (a desktop or taskbar shortcut keeps whatever else its owner set).
bool refreshShortcutIcon(const fs::path& link, const fs::path& target, const fs::path& icon);
// The picture file a shortcut uses; empty if it cannot be read.
fs::path shortcutIcon(const fs::path& link);
// Asks Windows to read the pictures of these files again, and to forget the ones it kept.
void refreshShellIcons(const std::vector<fs::path>& changed);

}  // namespace fd::ui
