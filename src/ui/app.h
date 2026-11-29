// Application controller: owns the engine and the windows and keeps them in step with
// the engine state. Also provides the tray icon, the panic hotkey and autostart.
#pragma once
#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "session/engine.h"

namespace fd::ui {

class MainWindow;
class SessionWindow;
class RequestWindow;
class IndicatorWindow;

struct AppOptions {
    fs::path dataDirectory;
    bool portable = false;
    bool minimized = false;
    bool customData = false;  // --data-dir was given
};

class App {
public:
    static App& get();
    int run(const AppOptions& options);

    Engine& engine() { return *engine_; }
    const AppOptions& options() const { return options_; }
    void showMain();
    // Starts (or focuses) a session window. Returns an error code on failure.
    std::string connect(const ConnectRequest& request);
    void reconnectPrompt(const std::string& id);  // shows the main window with the ID filled in
    void viewerClosed(const std::shared_ptr<ViewerSession>& session);
    void applyLanguage();
    void setAutostart(bool enabled);
    void quit();
    // Runs a function on the UI thread (callable from any thread).
    void post(std::function<void()> action);
    void notify(const std::wstring& title, const std::wstring& text);
    // Answers WM_QUERYENDSESSION: a shutdown or restart asked for by the remote operator is
    // vetoed; the owner's own, signing out and installers are let through.
    bool mayEndSession(HWND window, LPARAM reason);

    static void copyText(const std::wstring& text);
    static void openPath(const fs::path& path);

private:
    App() = default;
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    void sync();
    void addTray();
    void refreshTrayIcon();  // after a change of resolution or scaling
    void trayMenu();
    std::wstring instanceName() const;

    AppOptions options_;
    std::unique_ptr<Engine> engine_;
    HWND hidden_ = nullptr;
    std::unique_ptr<MainWindow> main_;
    std::map<ViewerSession*, std::unique_ptr<SessionWindow>> sessions_;
    std::unique_ptr<RequestWindow> request_;
    std::unique_ptr<IndicatorWindow> indicator_;
    std::vector<std::unique_ptr<class Window>> closing_;  // windows destroyed after their handlers return
    std::atomic<bool> syncPending_{false};
    std::mutex postMutex_;
    std::vector<std::function<void()>> posted_;
    UINT taskbarCreated_ = 0;
    bool trayAdded_ = false;
    int trayIconSize_ = 0;
    bool toasts_ = false;  // installed edition: notifications are Windows toasts
    unsigned seenRefused_ = 0;     // power commands refused in the current incoming session
    uint64_t refusedNoticeAt_ = 0;
    bool quitting_ = false;
};

}  // namespace fd::ui
