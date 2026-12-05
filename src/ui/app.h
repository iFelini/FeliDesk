// Application controller: owns the engine and the windows and keeps them in step with
// the engine state. Also provides the tray icon, the panic hotkey and autostart.
#pragma once
#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "session/engine.h"
#include "update/updater.h"
#ifndef _WIN32
#include <functional>
#include <vector>

#include "input/clipboard.h"
#include "ui/uicompat.h"
#endif

namespace fd::ui {

class MainWindow;
class SessionWindow;
class RequestWindow;
class IndicatorWindow;
#ifndef _WIN32
using ClipboardSync = input::ClipboardSync;
#endif

struct AppOptions {
    fs::path dataDirectory;
    bool portable = false;
    bool minimized = false;
    bool customData = false;  // --data-dir was given
};

#ifndef _WIN32
class Tray;
// Asks the program running with this data folder to end the session on this computer; false if none runs.
bool stopRunningSession(const fs::path& dataDirectory);
#endif

#ifdef _WIN32
class App {
public:
    static App& get();
    int run(const AppOptions& options);

    Engine& engine() { return *engine_; }
    update::Updater& updater() { return *updater_; }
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
    std::unique_ptr<update::Updater> updater_;
    std::string announced_;  // newer version already notified
    uint64_t startedMs_ = 0;
    bool offered_ = false;  // the question asked at start-up
    void updateChanged();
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
    bool quitting_ = false;
};

#else
class App {
public:
    static App& get();
    int run(const AppOptions& options);
    Engine& engine() { return *engine_; }
    update::Updater& updater() { return *updater_; }
    const AppOptions& options() const { return options_; }
    void showMain();
    // Starts (or focuses) a session window. Returns an error code on failure.
    std::string connect(const ConnectRequest& request);
    void reconnectPrompt(const std::string& id);  // shows the main window with the ID filled in
    void viewerClosed(const std::shared_ptr<ViewerSession>& session);
    void applyLanguage();
    void setAutostart(bool enabled);
    void quit();
    bool trayShown() const;  // some panel shows the icon beside the clock
    // Runs a function on the UI thread (callable from any thread).
    void post(std::function<void()> action);
    void notify(const std::wstring& title, const std::wstring& text);
    static void copyText(const std::wstring& text);
    static void openPath(const fs::path& path);

private:
    App() = default;
    void sync();
    void updateChanged();
    std::string announced_;  // newer version already notified
    uint64_t startedMs_ = 0;
    bool offered_ = false;  // the question asked at start-up
    fs::path relaunch_;     // the new AppImage, started once this program has ended
    AppOptions options_;
    std::unique_ptr<Engine> engine_;
    std::unique_ptr<update::Updater> updater_;
    std::unique_ptr<ClipboardSync> clipboard_;
    std::unique_ptr<Tray> tray_;
    void openTray();
    std::unique_ptr<MainWindow> main_;
    std::map<ViewerSession*, std::unique_ptr<SessionWindow>> sessions_;
    std::unique_ptr<RequestWindow> request_;
    std::unique_ptr<IndicatorWindow> indicator_;
    std::vector<std::unique_ptr<class Window>> closing_;  // windows destroyed after their handlers return
    std::atomic<bool> syncPending_{true};
    std::mutex postMutex_;
    std::vector<std::function<void()>> posted_;
    std::atomic<bool> quitting_{false};
};

#endif  // _WIN32

}  // namespace fd::ui
