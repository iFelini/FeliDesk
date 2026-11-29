// Chat and file transfer panels, shared by the viewer's session window and the host's
// session indicator.
#pragma once
#include <set>

#include "session/session.h"
#include "ui/widgets.h"
#include "ui/window.h"

#include <shellapi.h>  // HDROP; needs windows.h from the headers above

namespace fd::ui {

class ChatPanel {
public:
    void draw(Ui& ui, const Rect& area, SessionBase& session);

private:
    std::wstring text_;
    size_t count_ = 0;
};

class FilesPanel {
public:
    // `viewer` panels can also browse the remote computer and download from it.
    explicit FilesPanel(bool viewer) : viewer_(viewer) {}
    void draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, bool allowed, HWND owner);
    // Paths dropped onto the window.
    static std::vector<std::wstring> droppedFiles(HDROP drop);

private:
    void transfers(Ui& ui, Rect area, files::TransferManager& manager, bool allowed);
    void browser(Ui& ui, Rect area, files::TransferManager& manager);
    bool viewer_;
    int tab_ = 0;
    std::set<std::string> selected_;
    std::string browsing_;
};

}  // namespace fd::ui
