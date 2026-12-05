// Chat and file transfer panels, shared by the viewer's session window and the host's
// session indicator.
#pragma once
#include <optional>
#include <set>

#include "session/session.h"
#include "ui/widgets.h"
#include "ui/window.h"

#ifdef _WIN32
#include <shellapi.h>  // HDROP; needs windows.h from the headers above
#endif

namespace fd::ui {

// The ready-made sets of permissions offered as tabs; anything else is the custom one.
enum class PermissionPreset { Full, View, Control, Custom };
// What a ready-made set switches on (not for Custom). None of them opens the whole file system:
// that one is only ever switched on by its own tile.
Permissions presetPermissions(PermissionPreset preset);
PermissionPreset presetOf(const Permissions& permissions);

// The permissions of whoever is connected, on the host's session indicator: the presets as tabs
// over a grid that never moves, where the colour of a tile alone says whether it is on.
class PermissionsPanel {
public:
    static constexpr float kHeight = 234;  // below the indicator's bar
    // Changes `permissions` as the owner clicks; `stopHint` names the key that ends the session.
    void draw(Ui& ui, Rect area, Permissions& permissions, std::wstring_view stopHint);

private:
    std::optional<Permissions> custom_;  // the last set of the owner's own, for this session
    bool onCustom_ = false;              // its tab was chosen, whatever it holds
};

class ChatPanel {
public:
    void draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, HWND owner);
    // Sends files as attachments (at most ten at a time).
    static void attach(const std::shared_ptr<SessionBase>& session, const std::vector<std::wstring>& paths);

private:
    float attachment(Ui& ui, const Rect& body, float y, size_t index, const ChatMessage& message);
    std::wstring text_;
    size_t count_ = 0;
    float height_ = 0;
};

class FilesPanel {
public:
    // `viewer` panels can also browse the remote computer and download from it.
    explicit FilesPanel(bool viewer) : viewer_(viewer) {}
    // A viewer gets one tab for the remote computer (`full`) and one for its shared folder
    // (`shared`), according to the permissions.
    void draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, bool allowed, bool full,
              bool shared, HWND owner);
    // The shared folder currently on screen, where dropped files should go; empty otherwise.
    std::string uploadTarget(const files::TransferManager& manager) const;
    // Paths dropped onto the window.
#ifdef _WIN32
    static std::vector<std::wstring> droppedFiles(HDROP drop);
#endif

private:
    void sessionBanner(Ui& ui, const Rect& r, const std::shared_ptr<SessionBase>& session);
    void transfers(Ui& ui, Rect area, files::TransferManager& manager, bool allowed);
    void browser(Ui& ui, Rect area, const std::shared_ptr<files::TransferManager>& manager, HWND owner);
    bool viewer_;
    static constexpr int kTransfers = 0, kComputer = 1, kShared = 2;
    int tab_ = kTransfers;
    std::set<std::string> selected_;
    std::string browsing_;  // folder open in the computer tab
    std::string sharePath_ = "share:";  // folder open in the shared folder tab
    uint64_t refreshed_ = 0;
};

}  // namespace fd::ui
