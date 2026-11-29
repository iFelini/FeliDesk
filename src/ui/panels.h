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
    // `full` tells whether the whole computer is open, or only its shared folder.
    void draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, bool allowed, bool full,
              HWND owner);
    // The shared folder currently on screen, where dropped files should go; empty otherwise.
    std::string uploadTarget(const files::TransferManager& manager) const;
    // Paths dropped onto the window.
    static std::vector<std::wstring> droppedFiles(HDROP drop);

private:
    void transfers(Ui& ui, Rect area, files::TransferManager& manager, bool allowed);
    void browser(Ui& ui, Rect area, const std::shared_ptr<files::TransferManager>& manager, HWND owner);
    bool viewer_;
    int tab_ = 0;
    std::set<std::string> selected_;
    std::string browsing_;
};

}  // namespace fd::ui
