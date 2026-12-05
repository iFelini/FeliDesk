// The application on Linux: owns the engine and the windows and keeps them in step with the engine
// state, as ui/app.cpp does on Windows. There is no tray icon: the program lives in its windows.
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include "core/log.h"
#include "files/share.h"
#include "input/remote_guard.h"
#include "ui/app.h"
#include "ui/changelog.h"
#include "ui/host_windows.h"
#include "ui/main_window.h"
#include "ui/session_window.h"
#include "ui/strings.h"
#include "ui/tray_linux.h"
#include "ui/uiclipboard.h"
#include "wayland/wayland_display.h"
#include "update_config.h"
#include "version.h"

extern char** environ;

namespace fd::ui {

namespace {
std::mutex gClipMutex;
std::wstring gClipText;     // the text on the clipboard, as the last change left it
input::ClipboardSync* gClip = nullptr;

// Runs a program without a shell and without waiting for it; false if it cannot be started
bool spawn(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return false;
    std::thread([pid] {
        int status = 0;
        waitpid(pid, &status, 0);
    }).detach();
    return true;
}

// One program per data folder: a second start only asks the first to show its window. The two talk over a
// socket in the data folder (a file of the owner only), so nobody else can ask for it.
std::string socketPath(const fs::path& dataDirectory) { return pathUtf8(dataDirectory / "felidesk.sock"); }

// The AppImage this program really runs from: the variables alone are not enough, they are inherited
// by whatever another AppImage starts (a terminal, say), and its file must never be written over.
fs::path ownAppImage() {
    const char* image = std::getenv("APPIMAGE");
    const char* mounted = std::getenv("APPDIR");
    if (!image || !mounted || !*image || !*mounted) return {};
    std::error_code ec;
    const std::string inside = pathUtf8(fs::canonical(utf8Path(mounted), ec)) + "/";
    if (ec || pathUtf8(exePath()).rfind(inside, 0) != 0 || !fs::is_regular_file(utf8Path(image), ec)) return {};
    return utf8Path(image);
}

bool fillAddress(const std::string& path, sockaddr_un& address) {
    if (path.size() >= sizeof(address.sun_path)) return false;
    std::memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return true;
}

// True if another program already runs here: it has been asked to show its window (unless `quiet`)
bool askRunningInstance(const std::string& path, bool quiet, const char* request = "show\n") {
    sockaddr_un address;
    if (!fillAddress(path, address)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    const bool connected = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    if (connected && !quiet) (void)!::write(fd, request, std::strlen(request));
    ::close(fd);
    return connected;
}

int openListener(const std::string& path) {
    sockaddr_un address;
    if (!fillAddress(path, address)) return -1;
    ::unlink(path.c_str());  // what is left by a program that did not end well
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return -1;
    }
    ::chmod(path.c_str(), 0600);
    return fd;
}
}  // namespace

std::wstring uiClipboardText() {
    std::lock_guard lock(gClipMutex);
    return gClipText;
}

void uiSetClipboardText(std::wstring_view text) {
    {
        std::lock_guard lock(gClipMutex);
        gClipText = std::wstring(text);
    }
    if (gClip) {
        input::ClipboardData data;
        data.text = narrow(text);
        gClip->apply(std::move(data));
    }
}

bool stopRunningSession(const fs::path& dataDirectory) {
    return askRunningInstance(socketPath(dataDirectory), false, "stop\n");
}

App& App::get() {
    static App app;
    return app;
}

int App::run(const AppOptions& options) {
    options_ = options;
    const std::string socket = socketPath(options_.dataDirectory);
    if (askRunningInstance(socket, options_.minimized)) return 0;  // already running: it shows its window
    logInit(options_.dataDirectory / "felidesk.log");
    try {
        engine_ = std::make_unique<Engine>(options_.dataDirectory);
        setLanguage(engine_->config().settings().language);
    } catch (const std::exception& e) {
        FD_ERROR("startup failed: {}", e.what());
        std::fprintf(stderr, "FeliDesk non puo' avviarsi / cannot start: %s\n", e.what());
        return 1;
    }
    {
        update::Options u;
        u.dataDirectory = options_.dataDirectory;
        u.currentVersion = FD_VERSION_STRING;
        u.repository = FD_UPDATE_REPOSITORY;
        u.publicKey = base64Decode(FD_UPDATE_PUBLIC_KEY).value_or(Bytes{});
        u.appImage = ownAppImage();
        // the new file is in place: this program ends, and only then the new one starts
        u.launch = [](const fs::path& image) {
            get().post([image] {
                get().relaunch_ = image;
                get().quit();
            });
            return true;
        };
        updater_ = std::make_unique<update::Updater>(std::move(u),
                                                     [] { get().post([] { get().updateChanged(); }); });
    }
    // what is copied elsewhere can be pasted into the fields of this program, and the other way round
    clipboard_ = std::make_unique<input::ClipboardSync>([](const input::ClipboardData& data) {
        if (data.text.empty()) return;
        std::lock_guard lock(gClipMutex);
        gClipText = widen(data.text);
    });
    gClip = clipboard_.get();

    main_ = std::make_unique<MainWindow>();
    main_->open();
    startedMs_ = steadyMs();
    if (const std::string seen = engine_->config().settings().seenVersion; seen != FD_VERSION_STRING) {
        auto news = engine_->config().firstRun() ? std::vector<const ReleaseNotes*>() : notesSince(seen, FD_VERSION_STRING);
        if (news.empty())
            engine_->config().update([](Settings& s) { s.seenVersion = FD_VERSION_STRING; });
        else
            main_->showNews(std::move(news));
    }
    engine_->setListener([this] {
        syncPending_ = true;
        wakeWindowEvents();
    });
    engine_->start();
    openTray();
    if (!options_.minimized) main_->show();

    // a second start of the program asks, over the socket, for the window
    std::atomic<bool> listening{true};
    int listener = openListener(socket);
    std::thread listenerThread;
    if (listener >= 0)
        listenerThread = std::thread([this, listener, &listening] {
            while (listening) {
                pollfd p{listener, POLLIN, 0};
                if (::poll(&p, 1, 300) <= 0) continue;
                const int client = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
                if (client < 0) continue;
                char word[8] = {};
                pollfd c{client, POLLIN, 0};
                if (::poll(&c, 1, 500) > 0 && ::read(client, word, sizeof(word) - 1) > 0) {
                    if (std::strncmp(word, "show", 4) == 0) post([this] { showMain(); });
                    if (std::strncmp(word, "stop", 4) == 0)
                        post([this] {
                            if (auto h = engine_->hostSession()) h->disconnect();
                        });
                }
                ::close(client);
            }
        });

    uint64_t lastSync = 0;
    while (!quitting_) {
        processWindowEvents(indicator_ ? 30 : 100);
        if (indicator_) indicator_->tick();
        std::vector<std::function<void()>> work;
        {
            std::lock_guard lock(postMutex_);
            work.swap(posted_);
        }
        for (auto& f : work) f();
        const uint64_t now = steadyMs();
        if (syncPending_.exchange(false) || now - lastSync >= 500) {
            lastSync = now;
            sync();
        }
        closing_.clear();
    }

    listening = false;
    if (listenerThread.joinable()) listenerThread.join();
    if (listener >= 0) {
        ::close(listener);
        ::unlink(socket.c_str());
    }
    engine_->setListener(nullptr);
    gClip = nullptr;
    updater_.reset();
    for (auto& [_, w] : sessions_) w->detach();
    sessions_.clear();
    tray_.reset();
    request_.reset();
    indicator_.reset();
    main_.reset();
    clipboard_.reset();
    engine_->shutdown();
    engine_.reset();
    if (!relaunch_.empty()) {
        std::vector<std::string> args{pathUtf8(relaunch_)};
        if (options_.customData) args.insert(args.end(), {"--data", pathUtf8(options_.dataDirectory)});
        // nothing is handed down to the new one, or the old AppImage would stay mounted as long as it runs
        for (int fd = 3; fd < 1024; ++fd) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (!spawn(std::move(args))) FD_WARN("the new version cannot be started: start FeliDesk again");
    }
    return 0;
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
    wakeWindowEvents();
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
            notify(tr(L"Richiesta di connessione", L"Connection request"), widen(snap.peerName) + L" · " + formatId(snap.peerId));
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
    // the key that ends the session from anywhere, while somebody is connected
    if (host && state == HostState::Active && !wayland::wanted())
        holdStopKey(true, [host] { host->disconnect(); });
    else
        holdStopKey(false);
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

// The icon beside the clock, where the desktop has a place for it
void App::openTray() {
    tray_.reset();
    TrayOptions t;
    t.open = narrow(tr(L"Apri FeliDesk", L"Open FeliDesk"));
    t.quit = narrow(tr(L"Esci", L"Quit"));
    const fs::path program = exePath().parent_path();
    for (const fs::path& candidate : {program / "felidesk.png", program.parent_path() / "share" / "felidesk" / "felidesk.png",
                                      fs::path(FD_SOURCE_ICON)}) {
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) {
            t.icon = candidate;
            break;
        }
    }
    t.onOpen = [this] { post([this] { showMain(); }); };
    t.onQuit = [this] {
        // closing the program is up to the person at this computer, not to who controls it
        const bool remote = input::latestActionInjected();
        post([this, remote] {
            if (!remote) quit();
        });
    };
    tray_ = Tray::create(std::move(t));
}

bool App::trayShown() const { return tray_ && tray_->shown(); }

void App::applyLanguage() {
    setLanguage(engine_->config().settings().language);
    openTray();
    if (main_) main_->invalidate();
    sync();
}

// Starts with the desktop session: a file of the autostart folder of the desktop (freedesktop.org)
void App::setAutostart(bool enabled) {
    engine_->config().update([&](Settings& s) { s.startWithWindows = enabled; });
    const fs::path file = xdgDir("XDG_CONFIG_HOME", ".config") / "autostart" / "felidesk.desktop";
    std::error_code ec;
    if (!enabled) {
        fs::remove(file, ec);
        return;
    }
    fs::create_directories(file.parent_path(), ec);
    const fs::path image = ownAppImage();  // the file that stays, not the place it is mounted in
    std::string command = "\"" + pathUtf8(image.empty() ? exePath() : image) + "\" --minimized";
    if (options_.customData) command += " --data \"" + pathUtf8(options_.dataDirectory) + "\"";
    const std::string text = "[Desktop Entry]\nType=Application\nName=FeliDesk\nExec=" + command +
                             "\nTerminal=false\nX-GNOME-Autostart-enabled=true\n";
    writeFileAtomic(file, text.data(), text.size());
}

// A notice of the desktop (notify-send), if the desktop has one
void App::notify(const std::wstring& title, const std::wstring& text) {
    spawn({"notify-send", "--app-name=FeliDesk", narrow(title), narrow(text)});
}

void App::quit() { quitting_ = true; }

void App::copyText(const std::wstring& text) { uiSetClipboardText(text); }

void App::openPath(const fs::path& path) {
    // Folders only, and a few kinds of file the person asked for: opening arbitrary received files is left to the person.
    std::error_code ec;
    if (fs::is_directory(path, ec) || files::isPicture(path) || path.extension() == ".txt" || path.extension() == ".log" ||
        path.extension() == ".md")
        spawn({"xdg-open", pathUtf8(path)});
}

}  // namespace fd::ui
