#include "input/power_guard.h"

#include <objbase.h>
#include <psapi.h>
#include <uiautomation.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/util.h"
#include "input/remote_guard.h"

namespace fd::input {
namespace {

std::mutex gOptionsMutex;
PowerGuardOptions gOptions;

std::wstring processName(DWORD id) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return {};
    wchar_t path[1024];
    DWORD size = 1024;
    std::wstring name;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        name.assign(path, size);
        name = name.substr(name.find_last_of(L'\\') + 1);
        CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
    }
    CloseHandle(process);
    return name;
}

// Where the owner's own power commands come from: these keep the privilege.
bool keepsPrivilege(const std::wstring& name) {
    static constexpr const wchar_t* keep[] = {
        L"runtimebroker.exe", L"sihost.exe",    L"winlogon.exe", L"dwm.exe",
        L"ctfmon.exe",        L"taskhostw.exe", L"applicationframehost.exe",
    };
    return isShellProcess(name) ||
           std::any_of(std::begin(keep), std::end(keep), [&](const wchar_t* k) { return name == k; });
}

// Programs that run commands: they lose the privilege even if they were already open.
bool runsCommands(const std::wstring& name) {
    static constexpr const wchar_t* shells[] = {
        L"cmd.exe",      L"powershell.exe", L"pwsh.exe",    L"powershell_ise.exe", L"windowsterminal.exe",
        L"wt.exe",       L"conhost.exe",    L"bash.exe",    L"wsl.exe",            L"wscript.exe",
        L"cscript.exe",  L"mshta.exe",      L"python.exe",  L"pythonw.exe",        L"node.exe",
        L"openconsole.exe",
    };
    return std::any_of(std::begin(shells), std::end(shells), [&](const wchar_t* s) { return name == s; });
}

std::set<DWORD> processes() {
    std::vector<DWORD> ids(1024);
    DWORD bytes = 0;
    while (EnumProcesses(ids.data(), static_cast<DWORD>(ids.size() * sizeof(DWORD)), &bytes) &&
           bytes == ids.size() * sizeof(DWORD))
        ids.resize(ids.size() * 2);
    ids.resize(bytes / sizeof(DWORD));
    return {ids.begin(), ids.end()};
}

bool privilege(const wchar_t* name, LUID& out) { return LookupPrivilegeValueW(nullptr, name, &out) != 0; }

// UI Automation, used from its own thread.
class Inspector {
public:
    Inspector() {
        if (FAILED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&automation_))))
            return;
        ComPtr<IUIAutomation2> two;
        if (SUCCEEDED(automation_.As(&two))) {
            two->put_ConnectionTimeout(400);
            two->put_TransactionTimeout(400);
        }
        automation_->get_ControlViewWalker(&walker_);
    }

    // True if the element at the point, or one of the controls containing it, turns off.
    bool powerAt(POINT point) {
        ComPtr<IUIAutomationElement> element;
        if (!automation_ || FAILED(automation_->ElementFromPoint(point, &element))) return false;
        return powerElement(element, 3);
    }

    // The same for whatever has the keyboard focus, including a typed power command.
    bool powerFocused() {
        ComPtr<IUIAutomationElement> element;
        if (!automation_ || FAILED(automation_->GetFocusedElement(&element)) || !element) return false;
        ComPtr<IUIAutomationValuePattern> value;
        CONTROLTYPEID kind = 0;
        element->get_CurrentControlType(&kind);
        if ((kind == UIA_EditControlTypeId || kind == UIA_ComboBoxControlTypeId) &&
            isShellProcess(describe(element.Get()).process) &&
            SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&value))) && value) {
            BSTR text = nullptr;
            if (SUCCEEDED(value->get_CurrentValue(&text)) && text) {
                const bool command = isPowerCommand({text, SysStringLen(text)});
                SysFreeString(text);
                if (command) return true;
            }
        }
        return powerElement(element, 1);
    }

    // Right click on the Start button opens the Win+X menu, which holds the power entries.
    bool startButtonAt(POINT point) {
        ComPtr<IUIAutomationElement> element;
        if (!automation_ || FAILED(automation_->ElementFromPoint(point, &element))) return false;
        // the point may fall on the picture inside the button: look at its containers too
        for (int i = 0; element && i < 4; ++i) {
            const UiTarget t = describe(element.Get());
            if (isShellProcess(t.process) && t.automationId == L"StartButton") return true;
            ComPtr<IUIAutomationElement> parent;
            if (!walker_ || FAILED(walker_->GetParentElement(element.Get(), &parent))) break;
            element = parent;
        }
        // On some builds the taskbar answers with itself: compare with the button's own area.
        wchar_t kind[64] = L"";
        const HWND taskbar = GetAncestor(WindowFromPoint(point), GA_ROOT);
        GetClassNameW(taskbar, kind, 64);
        if (wcscmp(kind, L"Shell_TrayWnd") != 0 && wcscmp(kind, L"Shell_SecondaryTrayWnd") != 0) return false;
        ComPtr<IUIAutomationElement> bar, start;
        ComPtr<IUIAutomationCondition> byId;
        VARIANT id{};
        id.vt = VT_BSTR;
        id.bstrVal = SysAllocString(L"StartButton");
        automation_->CreatePropertyCondition(UIA_AutomationIdPropertyId, id, &byId);
        if (byId && SUCCEEDED(automation_->ElementFromHandle(taskbar, &bar)) && bar)
            bar->FindFirst(TreeScope_Descendants, byId.Get(), &start);
        VariantClear(&id);
        RECT area{};
        return start && SUCCEEDED(start->get_CurrentBoundingRectangle(&area)) && PtInRect(&area, point);
    }

private:
    static std::wstring take(BSTR text) {
        std::wstring out = text ? std::wstring(text, SysStringLen(text)) : std::wstring();
        if (text) SysFreeString(text);
        return out;
    }
    static UiTarget describe(IUIAutomationElement* element) {
        UiTarget t;
        int id = 0;
        if (SUCCEEDED(element->get_CurrentProcessId(&id))) t.process = processName(static_cast<DWORD>(id));
        BSTR text = nullptr;
        if (SUCCEEDED(element->get_CurrentName(&text))) t.name = take(text);
        text = nullptr;
        if (SUCCEEDED(element->get_CurrentAutomationId(&text))) t.automationId = take(text);
        return t;
    }
    bool powerElement(ComPtr<IUIAutomationElement> element, int parents) {
        for (int i = 0; element && i <= parents; ++i) {
            if (isPowerControl(describe(element.Get()))) return true;
            ComPtr<IUIAutomationElement> parent;
            if (!walker_ || FAILED(walker_->GetParentElement(element.Get(), &parent))) break;
            element = parent;
        }
        return false;
    }

    ComPtr<IUIAutomation> automation_;
    ComPtr<IUIAutomationTreeWalker> walker_;
};

struct Surface {
    std::wstring process, title, className;
};

Surface surfaceOf(HWND window) {
    Surface s;
    if (!window) return s;
    window = GetAncestor(window, GA_ROOT);
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    s.process = processName(id);
    wchar_t text[128] = L"";
    GetClassNameW(window, text, 128);
    s.className = text;
    // answered by the window manager, without waiting for the other program
    wchar_t title[128] = L"";
    if (InternalGetWindowText(window, title, 128)) s.title = title;
    return s;
}

bool isShutdownDialog(const Surface& s) {
    return s.className == L"#32770" && isShellProcess(s.process) && isShutdownDialogTitle(s.title);
}

// A shell dialog (such as Run) whose text box holds a power command: its OK button would run it.
bool dialogHoldsPowerCommand(HWND window) {
    bool found = false;
    EnumChildWindows(
        window,
        [](HWND child, LPARAM result) -> BOOL {
            wchar_t kind[32] = L"", text[512] = L"";
            GetClassNameW(child, kind, 32);
            DWORD_PTR length = 0;
            if (_wcsicmp(kind, L"Edit") == 0 &&
                SendMessageTimeoutW(child, WM_GETTEXT, 512, reinterpret_cast<LPARAM>(text),
                                    SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &length) &&
                isPowerCommand(text)) {
                *reinterpret_cast<bool*>(result) = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

}  // namespace

bool holdsShutdownPrivilege(DWORD processId, bool* known) {
    if (known) *known = false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;
    HANDLE token = nullptr;
    bool holds = false;
    LUID wanted{};
    if (OpenProcessToken(process, TOKEN_QUERY, &token) && privilege(SE_SHUTDOWN_NAME, wanted)) {
        DWORD size = 0;
        GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
        std::vector<uint8_t> buffer(size);
        if (size && GetTokenInformation(token, TokenPrivileges, buffer.data(), size, &size)) {
            if (known) *known = true;
            const auto* list = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
            for (DWORD i = 0; i < list->PrivilegeCount; ++i)
                if (list->Privileges[i].Luid.LowPart == wanted.LowPart &&
                    list->Privileges[i].Luid.HighPart == wanted.HighPart)
                    holds = true;
        }
    }
    if (token) CloseHandle(token);
    CloseHandle(process);
    return holds;
}

bool removeShutdownPrivilege(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;
    HANDLE token = nullptr;
    bool done = false;
    if (OpenProcessToken(process, TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        done = true;
        for (const wchar_t* name : {SE_SHUTDOWN_NAME, SE_REMOTE_SHUTDOWN_NAME}) {
            TOKEN_PRIVILEGES change{};
            change.PrivilegeCount = 1;
            change.Privileges[0].Attributes = SE_PRIVILEGE_REMOVED;
            if (privilege(name, change.Privileges[0].Luid) &&
                !AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr))
                done = false;
        }
        CloseHandle(token);
    }
    CloseHandle(process);
    return done;
}

struct PowerGuard::Impl {
    PowerGuardOptions options;
    std::function<void()> blocked;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> activity{0};  // latest remote key or button press
    std::mutex mutex;
    std::condition_variable wake;
    // requests for the inspector thread
    std::deque<std::packaged_task<bool(Inspector&)>> questions;
    std::condition_variable asked;
    std::thread watcher, inspector;
    // events whose press was refused: their release is refused too
    std::set<uint32_t> held;
    bool winDown = false, altDown = false;

    void watch() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        const DWORD self = GetCurrentProcessId();
        DWORD session = 0;
        ProcessIdToSessionId(self, &session);
        auto consider = [&](DWORD id, bool alreadyRunning) {
            DWORD theirs = 0;
            if (!id || id == self || !ProcessIdToSessionId(id, &theirs) || theirs != session) return;
            if (options.scope && !options.scope(id)) return;
            const std::wstring name = processName(id);
            if (name.empty() || keepsPrivilege(name)) return;
            if (alreadyRunning && !runsCommands(name)) return;
            removeShutdownPrivilege(id);
            // the command itself, started by the remote operator: end it at once
            if (!alreadyRunning && name == L"shutdown.exe" && latestActionInjected()) {
                if (HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, id)) {
                    TerminateProcess(process, ERROR_ACCESS_DENIED);
                    CloseHandle(process);
                    FD_WARN("a shutdown command started from remote has been stopped");
                    blocked();
                }
            }
        };
        // cancelling a pending shutdown needs the privilege enabled in this process
        if (options.cancelShutdowns) {
            HANDLE token = nullptr;
            if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
                TOKEN_PRIVILEGES change{};
                change.PrivilegeCount = 1;
                change.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                if (privilege(SE_SHUTDOWN_NAME, change.Privileges[0].Luid))
                    AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr);
                CloseHandle(token);
            }
        }
        std::set<DWORD> seen = processes();
        for (DWORD id : seen) consider(id, true);
        uint64_t lastAbort = 0;
        while (!stop) {
            {
                std::unique_lock lock(mutex);
                // quickly right after remote input, which is what starts programs
                const bool busy = steadyMs() - activity < 4000;
                const uint64_t before = activity;
                wake.wait_for(lock, std::chrono::milliseconds(busy ? 10 : 200),
                              [&] { return stop || activity != before; });
            }
            if (stop) break;
            std::set<DWORD> now = processes();
            for (DWORD id : now)
                if (!seen.contains(id)) consider(id, false);
            seen = std::move(now);
            if (options.cancelShutdowns && latestActionInjected() && steadyMs() - lastAbort >= 200) {
                lastAbort = steadyMs();
                if (AbortSystemShutdownW(nullptr)) {
                    FD_WARN("a pending shutdown requested during remote control has been cancelled");
                    blocked();
                }
            }
        }
    }

    void inspect() {
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        {
            Inspector engine;
            while (true) {
                std::packaged_task<bool(Inspector&)> task;
                {
                    std::unique_lock lock(mutex);
                    asked.wait(lock, [&] { return stop || !questions.empty(); });
                    if (stop) break;
                    task = std::move(questions.front());
                    questions.pop_front();
                }
                task(engine);
            }
        }
        CoUninitialize();
    }

    // `unanswered` is the verdict if the shell does not answer in time.
    bool ask(std::function<bool(Inspector&)> question, bool unanswered) {
        std::packaged_task<bool(Inspector&)> task(std::move(question));
        auto answer = task.get_future();
        {
            std::lock_guard lock(mutex);
            questions.push_back(std::move(task));
        }
        asked.notify_all();
        if (answer.wait_for(std::chrono::milliseconds(900)) != std::future_status::ready) return unanswered;
        try {
            return answer.get();
        } catch (const std::exception&) {
            return unanswered;
        }
    }

    bool refusesButton(const InputEvent& e) {
        POINT point{};
        if (!GetCursorPos(&point)) return false;
        const HWND under = WindowFromPoint(point);
        const Surface surface = surfaceOf(under);
        if (isShutdownDialog(surface)) return true;
        if (!isShellProcess(surface.process)) return false;
        if (surface.className == L"#32770" && dialogHoldsPowerCommand(GetAncestor(under, GA_ROOT))) {
            // only closing the dialog or editing the text remains possible
            wchar_t kind[32] = L"";
            GetClassNameW(under, kind, 32);
            if (_wcsicmp(kind, L"Button") == 0) return true;
        }
        // folder windows and the desktop hold no power controls: no need to inspect them
        if (surface.className == L"CabinetWClass" || surface.className == L"Progman" ||
            surface.className == L"WorkerW")
            return false;
        // the Start menu is where the power button lives: no answer there means no
        const bool strict = surface.process == L"startmenuexperiencehost.exe";
        if (e.data == 1 && ask([point](Inspector& i) { return i.startButtonAt(point); }, false)) return true;
        return ask([point](Inspector& i) { return i.powerAt(point); }, strict);
    }

    bool refusesKey(const InputEvent& e) {
        if (isPowerKey(e)) return true;
        if (winDown && e.vk == 'X') return true;
        const Surface front = surfaceOf(GetForegroundWindow());
        if (isShutdownDialog(front)) return e.vk != VK_ESCAPE;
        // Alt+F4 with the desktop or the taskbar in front opens the shutdown dialog
        if (altDown && e.vk == VK_F4 &&
            (front.process.empty() || front.className == L"Progman" || front.className == L"WorkerW" ||
             front.className == L"Shell_TrayWnd"))
            return true;
        if (e.vk == VK_RETURN && front.className == L"#32770" && isShellProcess(front.process) &&
            dialogHoldsPowerCommand(GetForegroundWindow()))
            return true;
        if ((e.vk == VK_RETURN || e.vk == VK_SPACE) && isShellProcess(front.process)) {
            const bool strict = front.process == L"startmenuexperiencehost.exe";
            return ask([](Inspector& i) { return i.powerFocused(); }, strict);
        }
        return false;
    }
};

void PowerGuard::configure(PowerGuardOptions options) {
    std::lock_guard lock(gOptionsMutex);
    gOptions = std::move(options);
}

PowerGuard::PowerGuard(std::function<void()> blocked) : impl_(std::make_unique<Impl>()) {
    {
        std::lock_guard lock(gOptionsMutex);
        impl_->options = gOptions;
    }
    impl_->blocked = std::move(blocked);
    impl_->watcher = std::thread([impl = impl_.get()] { impl->watch(); });
    impl_->inspector = std::thread([impl = impl_.get()] { impl->inspect(); });
}

PowerGuard::~PowerGuard() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    impl_->asked.notify_all();
    impl_->watcher.join();
    impl_->inspector.join();
}

bool PowerGuard::allows(const InputEvent& e) {
    Impl& s = *impl_;
    const auto type = static_cast<InputType>(e.type);
    if (type == InputType::ReleaseAll) {
        s.winDown = s.altDown = false;
        s.held.clear();
        return true;
    }
    if (type != InputType::Key && type != InputType::MouseButton) return true;
    const bool down = (e.flags & kInputDown) != 0;
    const uint32_t id = type == InputType::Key
                            ? 0x10000u | (static_cast<uint32_t>(e.scan) << 20) | e.vk
                            : 0x20000u | static_cast<uint32_t>(e.data);
    if (type == InputType::Key) {
        if (e.vk == VK_LWIN || e.vk == VK_RWIN) s.winDown = down;
        if (e.vk == VK_MENU || e.vk == VK_LMENU || e.vk == VK_RMENU) s.altDown = down;
    }
    if (!down) return s.held.erase(id) == 0;
    s.activity = steadyMs();
    s.wake.notify_all();
    const bool refused = type == InputType::Key ? s.refusesKey(e) : s.refusesButton(e);
    if (refused) {
        s.held.insert(id);
        FD_WARN("a remote action that would turn off or suspend this computer was not performed");
        s.blocked();
    }
    return !refused;
}

}  // namespace fd::input
