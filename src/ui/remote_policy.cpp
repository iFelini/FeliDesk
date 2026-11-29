#include "ui/remote_policy.h"

#include <algorithm>

namespace fd::ui {

bool remoteMayUse(std::string_view widget) {
    // the segments of a segmented control are "<id>#<index>"
    const std::string_view id = widget.substr(0, widget.find('#'));
    // Looking around, own conveniences, and ending the session. Nothing here changes who may
    // connect, what they may do, which server is used or what keeps running.
    static constexpr std::string_view exact[] = {
        "win.min", "win.max", "win.close",  // closing is refused where it would quit
        "nav0", "nav1", "nav2",             // Home, Devices, Settings
        "settings.menu0", "settings.menu1", "settings.menu3", "settings.menu4",  // not Network:
                                                                                 // it shows the server key
        "home.copyid", "home.copycode", "home.filter", "devices.filter",
        "general.language", "general.folder.open", "about.guide", "about.licences",
        "about.news", "news.close", "offer.later",  // reading the news and putting an update off
        "ind.stop", "ind.files", "ind.chat", "ind.perms",
    };
    if (std::find(std::begin(exact), std::end(exact), id) != std::end(exact)) return true;
    // video preferences, the chat, and files within the permission the owner has granted
    if (id.starts_with("video.") || id.starts_with("chat.")) return true;
    if (id == "files.send" || id == "files.sendfolder" || id == "files.tab" || id == "files.list") return true;
    // accepting a file offered to this computer stays with the owner
    if (id.starts_with("transfer.")) return id.ends_with(".x") || id.ends_with(".open");
    // favourites are a bookmark, nothing more
    if (id.starts_with("dev.") || id.starts_with("home.dev.")) return id.ends_with(".star");
    return false;
}

}  // namespace fd::ui
