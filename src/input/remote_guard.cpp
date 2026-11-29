#include "input/remote_guard.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "core/log.h"
#include "core/util.h"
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
    if (code == HC_ACTION) {
        const auto& mouse = *reinterpret_cast<MSLLHOOKSTRUCT*>(l);
        ownerMouse().event((mouse.flags & LLMHF_INJECTED) != 0, static_cast<UINT>(w), mouse.pt, steadyMs());
    }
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
        POINT pointer{};
        ownerMouse().reset(GetCursorPos(&pointer) ? std::optional<POINT>(pointer) : std::nullopt);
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

void OwnerMouse::event(bool injected, UINT message, POINT at, uint64_t now) {
    std::lock_guard lock(mutex_);
    const int travelled = pointer_ && message == WM_MOUSEMOVE
                              ? std::max(std::abs(at.x - pointer_->x), std::abs(at.y - pointer_->y))
                              : 0;
    pointer_ = at;
    if (injected) return;
    const bool holding = ever_ && now - used_ < kHoldMs;
    if (message == WM_MOUSEMOVE && !holding) {
        if (now - window_ > 300) {
            window_ = now;
            travel_ = 0;
        }
        travel_ += travelled;
        if (travel_ < kMinTravel) return;
    }
    ever_ = true;
    used_ = now;
    owner_ = at;
}

bool OwnerMouse::active(uint64_t now) const {
    std::lock_guard lock(mutex_);
    return ever_ && now - used_ < kHoldMs;
}

std::optional<POINT> OwnerMouse::position() const {
    std::lock_guard lock(mutex_);
    return owner_;
}

uint64_t OwnerMouse::lastUse() const {
    std::lock_guard lock(mutex_);
    return ever_ ? used_ : 0;
}

void OwnerMouse::reset(std::optional<POINT> pointer) {
    std::lock_guard lock(mutex_);
    pointer_ = owner_ = pointer;
    ever_ = false;
    used_ = window_ = 0;
    travel_ = 0;
}

OwnerMouse& ownerMouse() {
    static OwnerMouse mouse;
    return mouse;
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
