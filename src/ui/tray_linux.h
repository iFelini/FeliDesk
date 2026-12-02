// The icon beside the clock on Linux: a "status notifier item" on the session bus, with its menu
// (com.canonical.dbusmenu). KDE, XFCE, Cinnamon, MATE and others show it; GNOME only with an extension
// for application indicators. Where nothing shows it, shown() stays false and the program behaves as
// without a tray.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "core/util.h"

namespace fd::ui {

struct TrayOptions {
    std::string title = "FeliDesk";
    std::string open, quit;  // the lines of the menu
    fs::path icon;           // a PNG picture; empty: the icon of the theme called "felidesk"
    // called on the thread of the tray: hand the work to the thread of the interface
    std::function<void()> onOpen, onQuit;
};

class Tray {
public:
    // Null if there is no session bus (or the program was built without it).
    static std::unique_ptr<Tray> create(TrayOptions options);
    ~Tray();
    Tray(const Tray&) = delete;
    Tray& operator=(const Tray&) = delete;

    bool shown() const;  // some panel has taken the icon

private:
    Tray() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fd::ui
