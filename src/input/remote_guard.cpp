#include "input/remote_guard.h"

#include <atomic>
#include <mutex>
#include <thread>

#include "core/log.h"
#include "input/injector.h"

namespace fd::input {
namespace {

std::atomic<int> gScopes{0};
std::atomic<bool> gInjected{false};

LRESULT CALLBACK keyboardHook(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && (w == WM_KEYDOWN || w == WM_SYSKEYDOWN)) {
        const auto& key = *reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
        gInjected = (key.flags & LLKHF_INJECTED) != 0;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

LRESULT CALLBACK mouseHook(int code, WPARAM w, LPARAM l) {
    // button presses and releases; moving the pointer does not count as an action
    if (code == HC_ACTION && w != WM_MOUSEMOVE && w != WM_MOUSEWHEEL && w != WM_MOUSEHWHEEL) {
        const auto& mouse = *reinterpret_cast<MSLLHOOKSTRUCT*>(l);
        gInjected = (mouse.flags & LLMHF_INJECTED) != 0;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// The two hooks live on their own thread, which does nothing else, so Windows never has to
// wait for them.
class Watcher {
public:
    Watcher() {
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        thread_ = std::thread([this, ready] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            MSG message;
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);  // creates the queue
            id_ = GetCurrentThreadId();
            HHOOK keys = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook, GetModuleHandleW(nullptr), 0);
            HHOOK mouse = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, GetModuleHandleW(nullptr), 0);
            if (!keys || !mouse) FD_WARN("cannot watch the input devices ({})", GetLastError());
            SetEvent(ready);
            while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
            if (keys) UnhookWindowsHookEx(keys);
            if (mouse) UnhookWindowsHookEx(mouse);
        });
        WaitForSingleObject(ready, INFINITE);
        CloseHandle(ready);
    }
    ~Watcher() {
        PostThreadMessageW(id_, WM_QUIT, 0, 0);
        thread_.join();
    }

private:
    DWORD id_ = 0;
    std::thread thread_;
};

std::mutex gWatcherMutex;
Watcher* gWatcher = nullptr;

}  // namespace

RemoteControlScope::RemoteControlScope() {
    std::lock_guard lock(gWatcherMutex);
    if (gScopes++ == 0) {
        gInjected = false;
        gWatcher = new Watcher();
    }
}

RemoteControlScope::~RemoteControlScope() {
    std::lock_guard lock(gWatcherMutex);
    if (--gScopes == 0) {
        delete gWatcher;
        gWatcher = nullptr;
    }
}

bool remoteControlActive() { return gScopes > 0; }

bool latestActionInjected() { return remoteControlActive() && gInjected; }

bool currentMessageIsRemote() {
    if (static_cast<ULONG_PTR>(GetMessageExtraInfo()) == kInjectedTag) return true;
    if (!remoteControlActive()) return false;
    if (InSendMessageEx(nullptr) != ISMEX_NOSEND) return true;
    INPUT_MESSAGE_SOURCE source{};
    return !GetCurrentInputMessageSource(&source) || source.originId != IMO_HARDWARE;
}

}  // namespace fd::input
