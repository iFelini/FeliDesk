// Windows shown on the controlled computer: the incoming connection request and the
// always visible session indicator.
#pragma once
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

class IndicatorWindow : public Window {
public:
    explicit IndicatorWindow(std::shared_ptr<HostSession> session);
    void open();
    void refresh();
    const std::shared_ptr<HostSession>& session() const { return session_; }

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
    std::shared_ptr<HostSession> session_;
    ChatPanel chat_;
    FilesPanel files_{false};
    Panel panel_ = Panel::None;
    int seenUnread_ = 0;
    std::string shown_;
};

}  // namespace fd::ui
