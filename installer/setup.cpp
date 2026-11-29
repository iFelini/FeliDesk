// FeliDesk setup: per-user installer and uninstaller (no administrator rights needed).
//   FeliDeskSetup.exe                  interactive installation
//   FeliDeskSetup.exe /S [/D=folder]   silent installation; /launch starts FeliDesk after it
//   uninstall.exe /uninstall [/S]      removal (settings and identity are kept unless asked)
#include <windows.h>

#include <knownfolders.h>
#include <objbase.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <tlhelp32.h>

#include <atomic>
#include <thread>

#include "ui/app_icon.h"
#include "ui/shortcuts.h"
#include "ui/strings.h"
#include "ui/window.h"
#include "version.h"

namespace {

using namespace fd;
using namespace fd::ui;

struct PayloadFile {
    int resource;
    const wchar_t* path;
};

// named after the version: Windows remembers pictures by file name
constexpr wchar_t kIconFile[] = L"felidesk-" FD_VERSION_WSTRING L".ico";

const PayloadFile kFiles[] = {
    {301, L"FeliDesk.exe"},
    {302, L"FeliDeskServer.exe"},
    {303, kIconFile},
    {310, L"docs\\GUIDA.md"},
    {311, L"docs\\SERVER.md"},
    {312, L"docs\\SICUREZZA.md"},
    {313, L"docs\\RAPPORTO_TEST.md"},
    {320, L"licenses\\THIRD_PARTY.md"},
    {321, L"licenses\\libdatachannel-MPL-2.0.txt"},
    {322, L"licenses\\libjuice-MPL-2.0.txt"},
    {323, L"licenses\\usrsctp-BSD-3-Clause.txt"},
    {324, L"licenses\\plog-MIT.txt"},
    {325, L"licenses\\mbedtls-Apache-2.0.txt"},
    {326, L"licenses\\opus-BSD.txt"},
    {327, L"licenses\\nlohmann-json-MIT.txt"},
    {328, L"licenses\\Outfit-OFL-1.1.txt"},
};

constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FeliDesk";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

fs::path defaultFolder() { return knownFolder(FOLDERID_LocalAppData) / L"Programs" / L"FeliDesk"; }
fs::path startShortcut() { return knownFolder(FOLDERID_Programs) / L"FeliDesk.lnk"; }
fs::path desktopShortcut() { return knownFolder(FOLDERID_Desktop) / L"FeliDesk.lnk"; }

fs::path installedFolder() {
    wchar_t value[1024];
    DWORD size = sizeof value;
    if (RegGetValueW(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", RRF_RT_REG_SZ, nullptr, value, &size) ==
        ERROR_SUCCESS)
        return value;
    return {};
}

bool sameFile(const fs::path& a, const fs::path& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

// Asks running copies from `folder` to close, ending them if they do not.
void closeRunning(const fs::path& folder) {
    std::vector<std::pair<DWORD, HANDLE>> running;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{sizeof entry};
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"FeliDesk.exe") != 0 && _wcsicmp(entry.szExeFile, L"FeliDeskServer.exe") != 0)
            continue;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE,
                                     entry.th32ProcessID);
        if (!process) continue;
        wchar_t path[2048];
        DWORD n = 2048;
        if (QueryFullProcessImageNameW(process, 0, path, &n) && sameFile(fs::path(path).parent_path(), folder))
            running.push_back({entry.th32ProcessID, process});
        else
            CloseHandle(process);
    }
    CloseHandle(snapshot);
    for (auto& [pid, process] : running) {
        EnumWindows(
            [](HWND window, LPARAM target) -> BOOL {
                DWORD owner = 0;
                GetWindowThreadProcessId(window, &owner);
                wchar_t name[64];
                // the hidden controller window of the application
                if (owner == static_cast<DWORD>(target) && GetClassNameW(window, name, 64) &&
                    wcsncmp(name, L"FeliDesk-", 9) == 0)
                    PostMessageW(window, WM_CLOSE, 0, 0);
                return TRUE;
            },
            static_cast<LPARAM>(pid));
    }
    for (auto& [pid, process] : running) {
        if (WaitForSingleObject(process, 5000) != WAIT_OBJECT_0) {
            TerminateProcess(process, 0);
            WaitForSingleObject(process, 3000);
        }
        CloseHandle(process);
    }
}

fs::path pinnedFolder() {
    return knownFolder(FOLDERID_RoamingAppData) / L"Microsoft" / L"Internet Explorer" / L"Quick Launch" /
           L"User Pinned" / L"TaskBar";
}

// The picture files of other versions.
void removeIcons(const fs::path& folder, const fs::path& keep) {
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().native();
        if (name.starts_with(L"felidesk-") && name.ends_with(L".ico") && !sameFile(it->path(), keep)) {
            std::error_code ignored;
            fs::remove(it->path(), ignored);
        }
    }
}

// Points every shortcut to the new picture and has Windows forget the old one.
void refreshIcons(const fs::path& folder, bool desktop) {
    const fs::path exe = folder / L"FeliDesk.exe", icon = folder / kIconFile;
    createShortcut(startShortcut(), exe, icon);
    std::error_code ec;
    if (desktop)
        createShortcut(desktopShortcut(), exe, icon);
    else if (fs::exists(desktopShortcut(), ec))
        refreshShortcutIcon(desktopShortcut(), exe, icon);
    std::vector<fs::path> changed = {exe, folder / L"FeliDeskServer.exe", folder / L"uninstall.exe", startShortcut(),
                                     desktopShortcut()};
    for (fs::directory_iterator it(pinnedFolder(), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == L".lnk" && refreshShortcutIcon(it->path(), exe, icon))
            changed.push_back(it->path());
    removeIcons(folder, icon);
    refreshShellIcons(changed);
}

void setString(HKEY key, const wchar_t* name, const std::wstring& value) {
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                   static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

std::wstring install(const fs::path& folder, bool desktop, bool autostart) {
    closeRunning(folder);
    std::error_code ec;
    uint64_t totalBytes = 0;
    for (const auto& f : kFiles) {
        HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(f.resource), RT_RCDATA);
        HGLOBAL data = resource ? LoadResource(nullptr, resource) : nullptr;
        if (!data) return tr(L"Il pacchetto di installazione è incompleto.", L"The setup package is incomplete.");
        const DWORD size = SizeofResource(nullptr, resource);
        const fs::path target = folder / f.path;
        fs::create_directories(target.parent_path(), ec);
        if (!writeFileAtomic(target, LockResource(data), size))
            return std::wstring(tr(L"Impossibile scrivere ", L"Cannot write ")) + target.wstring();
        totalBytes += size;
    }
    const fs::path self = exePath(), uninstaller = folder / L"uninstall.exe";
    if (!sameFile(self, uninstaller) && !CopyFileW(self.c_str(), uninstaller.c_str(), FALSE))
        return tr(L"Impossibile creare il programma di rimozione.", L"Cannot create the uninstaller.");
    totalBytes += fs::file_size(uninstaller, ec);
    const fs::path exe = folder / L"FeliDesk.exe";
    refreshIcons(folder, desktop);

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS)
        return tr(L"Impossibile registrare il programma.", L"Cannot register the program.");
    setString(key, L"DisplayName", L"FeliDesk");
    setString(key, L"DisplayVersion", FD_VERSION_WSTRING);
    setString(key, L"Publisher", L"FeliDesk");
    setString(key, L"InstallLocation", folder.wstring());
    setString(key, L"DisplayIcon", exe.wstring());
    setString(key, L"UninstallString", L"\"" + uninstaller.wstring() + L"\" /uninstall");
    setString(key, L"QuietUninstallString", L"\"" + uninstaller.wstring() + L"\" /uninstall /S");
    const DWORD one = 1, kilobytes = static_cast<DWORD>(totalBytes / 1024);
    RegSetValueExW(key, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one);
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one);
    RegSetValueExW(key, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&kilobytes), sizeof kilobytes);
    RegCloseKey(key);

    if (autostart && RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                                     nullptr) == ERROR_SUCCESS) {
        setString(key, L"FeliDesk", L"\"" + exe.wstring() + L"\" --minimized");
        RegCloseKey(key);
    }
    return {};
}

// Starts FeliDesk once with the autostart choice reflected in its settings.
void launch(const fs::path& folder) {
    const fs::path exe = folder / L"FeliDesk.exe";
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL);
}

void uninstall(const fs::path& folder, bool removeData) {
    closeRunning(folder);
    std::error_code ec;
    for (const auto& f : kFiles) fs::remove(folder / f.path, ec);
    removeIcons(folder, {});
    fs::remove(folder / L"docs", ec);  // only succeeds when empty
    fs::remove(folder / L"licenses", ec);
    DeleteFileW(startShortcut().c_str());
    DeleteFileW(desktopShortcut().c_str());
    // remove the autostart entry only if it points into this installation
    wchar_t run[2048];
    DWORD size = sizeof run;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"FeliDesk", RRF_RT_REG_SZ, nullptr, run, &size) == ERROR_SUCCESS &&
        std::wstring(run).find(folder.wstring()) != std::wstring::npos)
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"FeliDesk");
    RegDeleteKeyW(HKEY_CURRENT_USER, kUninstallKey);
    const fs::path data = knownFolder(FOLDERID_RoamingAppData) / L"FeliDesk";
    for (fs::directory_iterator it(data, ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().native();
        if (name.starts_with(L"notification-") && name.ends_with(L".png")) {
            std::error_code ignored;
            fs::remove(it->path(), ignored);
        }
    }
    if (removeData) {
        for (const wchar_t* name : {L"settings.json", L"settings.json.bad", L"identity.bin", L"felidesk.log",
                                    L"felidesk.log.old"})
            fs::remove(data / name, ec);
        fs::remove(data, ec);
    }
}

// The uninstaller cannot delete its own file while running: a short lived command does.
void removeSelfLater(const fs::path& folder) {
    const fs::path self = exePath();
    if (!sameFile(self.parent_path(), folder)) return;
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    // paths containing these characters cannot be passed safely to the command interpreter
    if (folder.wstring().find_first_of(L"%^&\"") != std::wstring::npos) return;
    std::wstring command = L"\"" + std::wstring(system) + L"\\cmd.exe\" /d /c ping -n 3 127.0.0.1 >nul & del /f /q \"" +
                           self.wstring() + L"\" & rmdir \"" + folder.wstring() + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, system, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

class SetupWindow : public Window {
public:
    SetupWindow(bool removing, fs::path folder) : removing_(removing), folder_(std::move(folder)) {}
    void open() {
        WindowOptions o;
        o.title = L"FeliDesk Setup";
        o.width = 560;
        o.height = 470;
        o.minWidth = 560;
        o.minHeight = 470;
        o.customFrame = true;
        o.resizable = false;
        o.titleBar = 56;
        create(o);
        show();
    }

protected:
    void onDestroyed() override { PostQuitMessage(0); }
    void onClose() override {
        if (state_ != State::Working) finish();
    }
    void finish() {
        destroy();
        PostQuitMessage(0);
    }

    void draw(Ui& ui) override {
        Canvas& c = ui.c;
        Rect all = clientRect();
        Rect bar = all.takeTop(56);
        if (state_ != State::Working) windowButtons(ui, bar, false, false);
        const Rect lang{20, 14, 130, 32};
        const int language = ui.segmented("setup.lang", lang, {L"IT", L"EN"}, italian() ? 0 : 1);
        if (language != (italian() ? 0 : 1)) {
            setLanguage(language ? "en" : "it");
            invalidate();
        }
        Rect body = all.inset(36, 0);
        body.h -= 30;
        Rect logo = body.takeTop(76, 12);
        const Rect mark{logo.cx() - 36, logo.y + 2, 72, 72};
        c.logo(mark);
        std::wstring title, detail;
        switch (state_) {
            case State::Ready:
                title = removing_ ? tr(L"Rimuovi FeliDesk", L"Remove FeliDesk")
                                  : tr(L"Installa FeliDesk ", L"Install FeliDesk ") + std::wstring(FD_VERSION_WSTRING);
                detail = folder_.wstring();
                break;
            case State::Working:
                title = removing_ ? tr(L"Rimozione in corso…", L"Removing…") : tr(L"Installazione in corso…",
                                                                                  L"Installing…");
                break;
            case State::Done:
                title = removing_ ? tr(L"FeliDesk è stato rimosso", L"FeliDesk has been removed")
                                  : tr(L"FeliDesk è pronto", L"FeliDesk is ready");
                detail = removing_ ? L""
                                   : tr(L"Lo trovi nel menu Start.", L"You will find it in the Start menu.");
                break;
            case State::Failed:
                title = tr(L"Operazione non riuscita", L"The operation failed");
                detail = error_;
                break;
        }
        c.text(title, body.takeTop(36, 4), {24, Weight::SemiBold, theme::kText, Align::Center});
        c.text(detail, body.takeTop(44, 14),
               {12.5f, Weight::Light, theme::kTextSoft, Align::Center, Align::Center, true});
        Rect actions = body.takeBottom(48);
        if (state_ == State::Ready) {
            Rect options = body;
            auto option = [&](const char* id, const wchar_t* text, bool& value) {
                if (ui.checkbox(id, options.takeTop(36, 4), text, value)) value = !value, invalidate();
            };
            if (removing_) {
                option("setup.data",
                       tr(L"Elimina anche identità, impostazioni e dispositivi salvati",
                          L"Also delete identity, settings and saved devices"),
                       removeData_);
            } else {
                option("setup.desktop", tr(L"Crea un collegamento sul desktop", L"Create a desktop shortcut"),
                       desktop_);
                option("setup.autostart", tr(L"Avvia FeliDesk con Windows", L"Start FeliDesk with Windows"),
                       autostart_);
                c.text(tr(L"Al primo avvio Windows può chiedere di consentire FeliDesk nel firewall.",
                          L"On first launch Windows may ask to allow FeliDesk through the firewall."),
                       options.takeTop(40), {11.5f, Weight::Light, theme::kTextDim, Align::Start, Align::Center, true});
            }
            const std::wstring go = removing_ ? tr(L"Rimuovi", L"Remove") : tr(L"Installa", L"Install");
            if (ui.button("setup.go", actions, go, removing_ ? ButtonKind::Danger : ButtonKind::Primary))
                ui.defer([this] { start(); });
        } else if (state_ == State::Working) {
            const float angle = static_cast<float>(steadyMs() % 1100) / 1100.0f * 360;
            c.ring(body.cx(), body.cy(), 22, theme::kChip, 4);
            c.arc(body.cx(), body.cy(), 22, angle, 100, Color(theme::kBlue), 4);
            ui.animate();
            if (finished_) {
                if (worker_.joinable()) worker_.join();
                state_ = error_.empty() ? State::Done : State::Failed;
                invalidate();
            }
        } else if (state_ == State::Done && !removing_) {
            const float half = (actions.w - 12) / 2;
            if (ui.button("setup.close", actions.takeLeft(half, 12), tr(L"Chiudi", L"Close"), ButtonKind::Ghost))
                ui.defer([this] { finish(); });
            if (ui.button("setup.launch", actions, tr(L"Avvia FeliDesk", L"Start FeliDesk"), ButtonKind::Primary))
                ui.defer([this] {
                    launch(folder_);
                    finish();
                });
        } else {
            if (ui.button("setup.close", actions, tr(L"Chiudi", L"Close"), ButtonKind::Primary))
                ui.defer([this] { finish(); });
        }
    }

public:
    ~SetupWindow() override {
        if (worker_.joinable()) worker_.join();
    }
    bool removed() const { return removing_ && state_ == State::Done; }

private:
    enum class State { Ready, Working, Done, Failed };
    void start() {
        state_ = State::Working;
        finished_ = false;
        worker_ = std::thread([this] {
            (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            try {
                if (removing_)
                    uninstall(folder_, removeData_);
                else
                    error_ = install(folder_, desktop_, autostart_);
            } catch (const std::exception& e) {
                error_ = widen(e.what());
            }
            CoUninitialize();
            finished_ = true;
        });
        invalidate();
    }

    bool removing_;
    fs::path folder_;
    State state_ = State::Ready;
    bool desktop_ = true, autostart_ = false, removeData_ = false;
    std::wstring error_;
    std::atomic<bool> finished_{false};
    std::thread worker_;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    bool silent = false, removing = false, start = false;
    fs::path folder;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring a = argv[i];
        if (_wcsicmp(a.c_str(), L"/S") == 0)
            silent = true;
        else if (_wcsicmp(a.c_str(), L"/launch") == 0)
            start = true;
        else if (_wcsicmp(a.c_str(), L"/uninstall") == 0)
            removing = true;
        else if (a.rfind(L"/D=", 0) == 0)
            folder = a.substr(3);
    }
    LocalFree(argv);
    if (removing) {
        // only the registered installation folder is ever removed
        folder = installedFolder();
        if (folder.empty()) folder = exePath().parent_path();
    } else if (folder.empty()) {
        folder = installedFolder();
        if (folder.empty()) folder = defaultFolder();
    }
    if (!folder.is_absolute()) return 2;
    setLanguage("");
    int result = 0;
    if (silent) {
        try {
            if (removing)
                uninstall(folder, false);
            else
                result = install(folder, false, false).empty() ? 0 : 1;
        } catch (const std::exception&) {
            result = 1;
        }
        if (removing) removeSelfLater(folder);
        // an update started by the program: it comes back also if the installation failed
        if (start && !removing) launch(folder);
    } else {
        bool removed = false;
        {
            SetupWindow window(removing, folder);
            window.open();
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            removed = window.removed();
        }
        if (removed) removeSelfLater(folder);
    }
    CoUninitialize();
    return result;
}
