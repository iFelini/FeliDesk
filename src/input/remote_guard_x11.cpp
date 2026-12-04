// The Linux side of the guard: the X server says which device each event came from, so the
// watcher (x11/input_watch) can tell the owner's mouse and keyboard from injected input.
#include <atomic>
#include <mutex>

#include "core/log.h"
#include "input/remote_guard.h"
#include "wayland/wayland_display.h"
#include "x11/input_watch.h"

namespace fd::input {
namespace {
std::atomic<int> gScopes{0};
std::atomic<bool> gInjected{false};
// when the latest button or key event came from a device of the person at this computer, and when from XTest
std::atomic<uint64_t> gRealAt{0}, gInjectedAt{0};
std::mutex gMutex;
std::unique_ptr<x11::InputWatcher> gWatcher;
constexpr UINT kButtonMessage = 0x0201;  // any message that is not a movement
}  // namespace

RemoteControlScope::RemoteControlScope() {
    std::lock_guard lock(gMutex);
    if (gScopes++ == 0) {
        gInjected = false;
        // On Wayland an X server knows the pointer only over its own windows, and not where on the screen:
        // where the owner left it cannot be told, and the viewer is shown no pointer of theirs
        int x = 0, y = 0;
        ownerMouse().reset(!wayland::wanted() && x11::pointerPosition(x, y) ? std::optional<POINT>(POINT{x, y})
                                                                           : std::nullopt);
        // On Wayland the X server sees what is injected through the compositor as the person's own, and nothing
        // of what happens outside X windows: no watching. What is remote is told by when it was injected.
        if (wayland::wanted()) return;
        x11::InputWatcher::Callbacks cb;
        cb.pointer = [](bool injected, bool motion, int px, int py, int moved) {
            ownerMouse().event(injected, motion ? kMouseMoveMessage : kButtonMessage, POINT{px, py}, steadyMs(),
                               moved < 0 ? std::nullopt : std::optional<int>(moved));
            if (!motion) {
                gInjected = injected;  // a button, not just a move, is an action
                (injected ? gInjectedAt : gRealAt) = steadyMs();
            }
        };
        cb.key = [](bool injected) {
            gInjected = injected;
            (injected ? gInjectedAt : gRealAt) = steadyMs();
        };
        gWatcher = x11::InputWatcher::start(std::move(cb));
        if (!gWatcher) FD_WARN("cannot watch the input devices: the owner's mouse cannot be told from injected input");
    }
}

RemoteControlScope::~RemoteControlScope() {
    std::lock_guard lock(gMutex);
    if (--gScopes == 0) gWatcher.reset();
}

bool remoteControlActive() { return gScopes > 0; }

namespace {
// On Wayland: whether the remote side injected something a moment ago
bool justInjected() {
    const uint64_t last = wayland::lastInjectedMs();
    return last && steadyMs() - last < 600;
}
}  // namespace

bool latestActionInjected() { return remoteControlActive() && (wayland::wanted() ? justInjected() : gInjected.load()); }

// Whether the click or key press that the interface is handling right now is the remote operator's. During
// remote control it is, unless the latest event came from a real device a moment ago; when the devices cannot
// be watched nothing can be told apart, and it is taken as remote.
bool currentMessageIsRemote() {
    if (!remoteControlActive()) return false;
    if (wayland::wanted()) return justInjected();
    if (!gWatcher) return true;
    const uint64_t now = steadyMs(), real = gRealAt, injected = gInjectedAt;
    if (real && now - real < 300 && real >= injected) return false;  // a real device acted a moment ago
    return true;  // during remote control, everything else counts as remote
}

}  // namespace fd::input
