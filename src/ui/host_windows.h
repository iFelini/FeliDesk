// Windows shown on the controlled computer: the incoming connection request and the
// always visible session indicator.
#pragma once
#include <climits>

#include "session/host_session.h"
#include "ui/panels.h"

namespace fd::ui {

// `window` moved, without changing size, so that it lies inside `area`.
RECT keepInside(RECT window, const RECT& area);

class RequestWindow : public Window {
public:
    explicit RequestWindow(std::shared_ptr<HostSession> session);
    void open();
    const std::shared_ptr<HostSession>& session() const { return session_; }

protected:
    void draw(Ui& ui) override;
    void onClose() override {
        if (!remoteInteraction()) session_->reject();
    }

private:
    std::shared_ptr<HostSession> session_;
    Permissions permissions_;
    bool trust_ = false;
    uint64_t openedAt_ = 0;
};

// A pointer with a name, drawn over the desktop for the owner alone: the mouse goes through
// it and it is left out of what the viewer receives. Beside the system pointer, which already
// has its colour, only the name is drawn. The name stays away while the pointer moves.
class PointerMark : public Window {
public:
    PointerMark(uint32_t colour, bool outOfCapture = true) : colour_(colour), outOfCapture_(outOfCapture) {}
    void place(POINT desktop, const std::wstring& name, bool dimmed, bool arrow = true);
    void conceal();

protected:
    void draw(Ui& ui) override;
    void onClose() override {}

private:
    const uint32_t colour_;
    const bool outOfCapture_;
    std::wstring name_;
    bool dimmed_ = false, arrow_ = true, named_ = true;
    uint64_t movedAt_ = 0;
    POINT at_{LONG_MIN, LONG_MIN};
};

class IndicatorWindow : public Window {
public:
    explicit IndicatorWindow(std::shared_ptr<HostSession> session);
    ~IndicatorWindow() override;
    void open();
    void refresh();
    const std::shared_ptr<HostSession>& session() const { return session_; }
    // Tests draw it outside the screen, where it is not normally allowed.
    void unconfined() { confined_ = false; }
#ifndef _WIN32
    void tick() { updateMarks(); }  // the names beside the pointers follow them (Windows has a timer)

protected:
    bool acceptsDrop() override;  // files dragged onto the island (Windows: a message of the window)
    void onDrop(const std::vector<std::wstring>& paths) override;

public:
#endif

protected:
    void draw(Ui& ui) override;
    void onClose() override {}  // the indicator cannot be closed while a session runs
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) override;

private:
    enum class Panel { None, Permissions, Chat, Files };
    void select(Panel panel);
    void collapse(bool collapsed);
    void resizeIsland();
    void pill(Ui& ui);
    void rememberPlace() const;
    bool collapsed_ = false;  // reduced to a small pill: still visible, out of the way
    bool confined_ = true;
    void grip(Ui& ui, float x, float cy);
    void updateMarks();
    HMONITOR dragScreen_ = nullptr;
    PointerMark viewerMark_, ownerMark_;
    std::shared_ptr<HostSession> session_;
    ChatPanel chat_;
    FilesPanel files_{false};
    PermissionsPanel permissionsPanel_;
    Panel panel_ = Panel::None;
    int seenUnread_ = 0;
    std::string shown_;
};

}  // namespace fd::ui
