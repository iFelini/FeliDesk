#include "ui/app.h"

#include "input/remote_guard.h"

#include <objbase.h>
#include <shellapi.h>

#include "core/log.h"
#include "files/share.h"
#include "ui/app_icon.h"
#include "ui/changelog.h"
#include "ui/host_windows.h"
#include "ui/main_window.h"
#include "ui/session_window.h"
#include "ui/strings.h"
#include "ui/toast.h"
#include "update_config.h"
#include "version.h"

namespace fd::ui {

namespace {
// Only the installed copy updates itself: the setup would not replace a portable one.
bool installedCopy() {
    wchar_t folder[1024];
    DWORD size = sizeof folder;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FeliDesk",
                     L"InstallLocation", RRF_RT_REG_SZ, nullptr, folder, &size) != ERROR_SUCCESS)
        return false;
    std::error_code ec;
    return fd::fs::equivalent(folder, fd::exePath().parent_path(), ec);
}
constexpr UINT kSync = WM_APP + 1;
constexpr UINT kTray = WM_APP + 2;
constexpr UINT kShow = WM_APP + 3;
constexpr UINT kPosted = WM_APP + 4;
constexpr UINT_PTR kClockTimer = 1;
constexpr int kPanicHotkey = 1;
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

// Scaling of the monitor that carries the taskbar, where tray icons and toasts appear.
UINT taskbarDpi() {
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const UINT dpi = taskbar ? GetDpiForWindow(taskbar) : 0;
    return dpi ? dpi : GetDpiForSystem();
}
}  // namespace

App& App::get() {
    static App app;
    return app;
}

std::wstring App::instanceName() const {
    // one instance per data directory
    std::wstring lower = options_.dataDirectory.native();
    CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
    const auto hash = crypto::sha256(lower.data(), lower.size() * sizeof(wchar_t));
    return L"FeliDesk-" + widen(hexEncode(hash.data(), 8));
}

int App::run(const AppOptions& options) {
    options_ = options;
    const std::wstring name = instanceName();
    HANDLE mutex = CreateMutexW(nullptr, TRUE, (L"Local\\" + name).c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(name.c_str(), nullptr)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, kShow, 0, 0);
        }
        if (mutex) CloseHandle(mutex);
        return 0;
    }
    logInit(options_.dataDirectory / L"felidesk.log");
    systemPointer().enable(options_.dataDirectory / L"pointer.changed");
    // The identity key is tied to this Windows account. A portable copy moved to another
    // PC (or a damaged file) needs a new identity, but only with the user's consent.
    const fs::path identity = options_.dataDirectory / L"identity.bin";
    std::error_code ec;
    if (fs::exists(identity, ec)) {
        try {
            crypto::Identity::loadOrCreate(identity);
        } catch (const std::exception& e) {
            FD_ERROR("identity cannot be loaded: {}", e.what());
            const int answer = MessageBoxW(
                nullptr,
                L"L'identità salvata non può essere letta: appartiene a un altro account Windows o a un altro PC, "
                L"oppure il file è danneggiato.\n\nCreare una nuova identità? Avrai un nuovo ID e il file vecchio "
                L"sarà conservato come identity.bin.old.\n\n"
                L"The saved identity cannot be read (other Windows account or PC, or damaged file). Create a new one? "
                L"You will get a new ID; the old file is kept as identity.bin.old.",
                L"FeliDesk", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
            const fs::path old = options_.dataDirectory / L"identity.bin.old";
            if (answer != IDYES || !MoveFileExW(identity.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                if (mutex) CloseHandle(mutex);
                return 1;
            }
        }
    }
    try {
        engine_ = std::make_unique<Engine>(options_.dataDirectory);
        setLanguage(engine_->config().settings().language);
        GfxCore::get();
    } catch (const std::exception& e) {
        FD_ERROR("startup failed: {}", e.what());
        MessageBoxW(nullptr, widen(std::string("FeliDesk non può avviarsi / cannot start:\n\n") + e.what()).c_str(),
                    L"FeliDesk", MB_ICONERROR);
        return 1;
    }

    toasts_ = adoptShortcutIdentity();

    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = name.c_str();
    RegisterClassW(&wc);
    hidden_ = CreateWindowExW(WS_EX_TOOLWINDOW, name.c_str(), L"FeliDesk", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                              wc.hInstance, nullptr);
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    addTray();
    // Ends every incoming session at once, whatever window has the focus.
    if (!RegisterHotKey(hidden_, kPanicHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F12))
        FD_WARN("panic hotkey Ctrl+Alt+F12 is already taken by another program");
    SetTimer(hidden_, kClockTimer, 500, nullptr);

    {
        update::Options u;
        u.dataDirectory = options_.dataDirectory;
        u.currentVersion = FD_VERSION_STRING;
        u.repository = FD_UPDATE_REPOSITORY;
        if (auto key = base64Decode(FD_UPDATE_PUBLIC_KEY)) u.publicKey = *key;
        u.enabled = installedCopy();
        // the setup closes this program, replaces it and starts it again
        u.launch = [](const fs::path& setup) {
            std::wstring command = L"\"" + setup.native() + L"\" /S /launch";
            STARTUPINFOW startup{sizeof startup};
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(setup.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                                &process))
                return false;
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        };
        updater_ = std::make_unique<update::Updater>(std::move(u),
                                                     [] { get().post([] { get().updateChanged(); }); });
    }

    main_ = std::make_unique<MainWindow>();
    main_->open();
    startedMs_ = steadyMs();
    // after an update: the news, until they are closed
    if (const std::string seen = engine_->config().settings().seenVersion; seen != FD_VERSION_STRING) {
        auto news = engine_->config().firstRun() ? std::vector<const ReleaseNotes*>()
                                                 : notesSince(seen, FD_VERSION_STRING);
        if (news.empty())
            engine_->config().update([](Settings& s) { s.seenVersion = FD_VERSION_STRING; });
        else
            main_->showNews(std::move(news));
    }
    engine_->setListener([this] {
        if (!syncPending_.exchange(true)) PostMessageW(hidden_, kSync, 0, 0);
    });
    engine_->start();
    if (!options_.minimized) main_->show();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        closing_.clear();
    }

    KillTimer(hidden_, kClockTimer);
    clearToasts();
    NOTIFYICONDATAW tray{sizeof tray};
    tray.hWnd = hidden_;
    tray.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &tray);
    engine_->setListener(nullptr);
    updater_.reset();
    for (auto& [_, w] : sessions_) w->detach();
    sessions_.clear();
    request_.reset();
    indicator_.reset();
    systemPointer().takeOff();
    main_.reset();
    engine_->shutdown();
    engine_.reset();
    DestroyWindow(hidden_);
    if (mutex) CloseHandle(mutex);
    return 0;
}

LRESULT CALLBACK App::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App& app = get();
    if (app.hidden_ == h) {
        try {
            return app.handle(m, w, l);
        } catch (const std::exception& e) {
            FD_ERROR("application message {} failed: {}", m, e.what());
        }
    }
    return DefWindowProcW(h, m, w, l);
}

LRESULT App::handle(UINT m, WPARAM w, LPARAM l) {
    if (m == taskbarCreated_ && taskbarCreated_) {
        trayAdded_ = false;
        addTray();
        return 0;
    }
    switch (m) {
        case kSync:
            syncPending_ = false;
            sync();
            return 0;
        case kShow:
            showMain();
            return 0;
        case kPosted: {
            std::vector<std::function<void()>> work;
            {
                std::lock_guard lock(postMutex_);
                work.swap(posted_);
            }
            for (auto& f : work) f();
            return 0;
        }
        case kTray: {
            const UINT event = LOWORD(l);
            if (event == NIN_SELECT || event == NIN_KEYSELECT || event == NIN_BALLOONUSERCLICK) showMain();
            if (event == WM_CONTEXTMENU) trayMenu();
            return 0;
        }
        case WM_HOTKEY:
            if (w == kPanicHotkey) engine_->disconnectIncoming();
            return 0;
        case WM_TIMER:
            if (w == kClockTimer) sync();
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
        case WM_DPICHANGED:
            refreshTrayIcon();
            break;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (w) {
                systemPointer().takeOff();
                engine_->shutdown();
            }
            return 0;
        case WM_CLOSE:
            quit();  // used by the installer to close a running copy
            return 0;
    }
    return DefWindowProcW(hidden_, m, w, l);
}

void App::updateChanged() {
    if (quitting_ || !updater_) return;
    const update::Snapshot s = updater_->snapshot();
    // asked only for what is found right after the start; later ones show in the Home page
    if (s.state == update::State::Available && !offered_ && main_ && steadyMs() - startedMs_ < 90000) {
        offered_ = true;
        if (engine_->config().settings().updatePopup) main_->offerUpdate();
    }
    if (s.state == update::State::Available && s.latest != announced_) {
        announced_ = s.latest;
        notify(L"FeliDesk", tr(L"È disponibile la versione ", L"Version available: ") + widen(s.latest));
    }
    if (main_) main_->invalidate();
}

void App::post(std::function<void()> action) {
    {
        std::lock_guard lock(postMutex_);
        posted_.push_back(std::move(action));
    }
    PostMessageW(hidden_, kPosted, 0, 0);
}

void App::sync() {
    if (quitting_ || !engine_) return;
    // incoming session: request dialog, then the always visible indicator
    auto host = engine_->hostSession();
    const HostState state = host ? host->snapshot().state : HostState::Ended;
    if (host && state == HostState::AwaitingApproval) {
        if (!request_ || request_->session() != host) {
            if (request_) closing_.push_back(std::move(request_));
            request_ = std::make_unique<RequestWindow>(host);
            request_->open();
            const auto snap = host->snapshot();
            notify(tr(L"Richiesta di connessione", L"Connection request"),
                   widen(snap.peerName) + L" · " + formatId(snap.peerId));
        }
    } else if (request_) {
        closing_.push_back(std::move(request_));
        closing_.back()->hide();
    }
    if (host && state == HostState::Active) {
        if (!indicator_ || indicator_->session() != host) {
            if (indicator_) closing_.push_back(std::move(indicator_));
            indicator_ = std::make_unique<IndicatorWindow>(host);
            indicator_->open();
        }
        indicator_->refresh();
    } else if (indicator_) {
        closing_.push_back(std::move(indicator_));
        closing_.back()->hide();
    }
    if (request_) request_->invalidate();
    for (auto& [_, w] : sessions_) w->refresh();
    if (main_ && main_->visible()) main_->refresh();
}

void App::showMain() {
    if (!main_) return;
    main_->show();
}

std::string App::connect(const ConnectRequest& request) {
    std::string error;
    auto session = engine_->connect(request, error);
    if (!session) return error;
    auto& window = sessions_[session.get()];
    if (!window) {
        window = std::make_unique<SessionWindow>(session);
        window->open();
    }
    window->show();
    return {};
}

void App::reconnectPrompt(const std::string& id) {
    showMain();
    if (main_) main_->prefill(id);
}

void App::viewerClosed(const std::shared_ptr<ViewerSession>& session) {
    auto it = sessions_.find(session.get());
    if (it != sessions_.end()) {
        it->second->detach();
        it->second->hide();
        closing_.push_back(std::move(it->second));
        sessions_.erase(it);
    }
    engine_->forgetViewer(session);
}

void App::applyLanguage() {
    setLanguage(engine_->config().settings().language);
    if (main_) main_->invalidate();
    sync();
}

void App::setAutostart(bool enabled) {
    engine_->config().update([&](Settings& s) { s.startWithWindows = enabled; });
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS)
        return;
    if (enabled) {
        std::wstring command = L"\"" + exePath().native() + L"\" --minimized";
        if (options_.customData) command += L" --data-dir \"" + options_.dataDirectory.native() + L"\"";
        RegSetValueExW(key, L"FeliDesk", 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                       static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"FeliDesk");
    }
    RegCloseKey(key);
}

void App::addTray() {
    NOTIFYICONDATAW n{sizeof n};
    n.hWnd = hidden_;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = kTray;
    trayIconSize_ = GetSystemMetricsForDpi(SM_CXSMICON, taskbarDpi());
    n.hIcon = appIcon(trayIconSize_);
    wcscpy_s(n.szTip, L"FeliDesk");
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &n) != 0;
    n.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &n);
}

void App::refreshTrayIcon() {
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, taskbarDpi());
    if (!trayAdded_ || size == trayIconSize_) return;
    NOTIFYICONDATAW n{sizeof n};
    n.hWnd = hidden_;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.hIcon = appIcon(size);
    wcscpy_s(n.szTip, L"FeliDesk");
    if (Shell_NotifyIconW(NIM_MODIFY, &n)) trayIconSize_ = size;
}

void App::notify(const std::wstring& title, const std::wstring& text) {
    if (toasts_) {
        // toasts show the logo at 48 px times the display scaling: supply exactly that size
        const fs::path picture =
            iconPicture(MulDiv(48, static_cast<int>(taskbarDpi()), 96), options_.dataDirectory);
        if (!picture.empty() &&
            showToast(title, text, picture, [] { get().post([] { get().showMain(); }); }))
            return;
    }
    if (!trayAdded_) return;
    NOTIFYICONDATAW n{sizeof n};
    n.hWnd = hidden_;
    n.uID = 1;
    n.uFlags = NIF_INFO | NIF_SHOWTIP;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
    // No large picture here: Windows would enlarge the tray icon, or shrink the program
    // icon badly (see toast.h). The notification header carries the logo.
    n.dwInfoFlags = NIIF_NONE | NIIF_RESPECT_QUIET_TIME;
    if (!Shell_NotifyIconW(NIM_MODIFY, &n)) FD_WARN("notification could not be shown ({})", GetLastError());
}

void App::trayMenu() {
    HMENU menu = CreatePopupMenu();
    auto host = engine_->hostSession();
    AppendMenuW(menu, MF_STRING, 1, tr(L"Apri FeliDesk", L"Open FeliDesk"));
    if (host)
        AppendMenuW(menu, MF_STRING, 2,
                    tr(L"Interrompi la sessione remota\tCtrl+Alt+F12", L"Stop the remote session\tCtrl+Alt+F12"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, tr(L"Esci", L"Quit"));
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(hidden_);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, 0, hidden_, nullptr);
    DestroyMenu(menu);
    if (choice == 1) showMain();
    if (choice == 2) engine_->disconnectIncoming();
    if (choice == 3) {
        // quitting would also stop the server and the protection of this computer
        if (input::latestActionInjected())
            notify(L"FeliDesk", tr(L"Solo chi è davanti a questo computer può chiudere FeliDesk.",
                                   L"Only the person at this computer can quit FeliDesk."));
        else
            quit();
    }
}

void App::quit() {
    if (quitting_) return;
    quitting_ = true;
    PostQuitMessage(0);
}

void App::copyText(const std::wstring& text) {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        }
    }
    CloseClipboard();
}

void App::openPath(const fs::path& path) {
    // Folders only: opening arbitrary received files is left to the user and Explorer.
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        // with the final separator Windows cannot take "folder" for "folder.exe" or ".bat"
        const std::wstring folder = (path / L"").native();
        ShellExecuteW(nullptr, L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (files::isPicture(path) || path.extension() == L".txt" || path.extension() == L".log" ||
               path.extension() == L".md") {
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

}  // namespace fd::ui
