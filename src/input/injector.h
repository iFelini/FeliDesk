// Applies remote mouse and keyboard events: with the official SendInput API on Windows, with
// XTest on Linux.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#ifdef _WIN32
#include <windows.h>
#endif

#include "core/util.h"
#include "session/protocol.h"

namespace fd::input {

// What the viewer may still do with the mouse while its owner is using it: nothing but let
// go of a button, where the pointer is. True if the event must be dropped.
bool yieldToOwner(InputEvent& event);

#ifndef _WIN32
}  // namespace fd::input
namespace fd::x11 {
class Display;
}
namespace fd::input {

// The Linux injector: events go to the X server through XTest. The connection is made when the
// first event arrives, so that a computer without a screen never needs it.
class InputInjector {
public:
    InputInjector();
    ~InputInjector();
    // The monitor the 0..65535 positions of the viewer refer to (position and size on the X screen).
    void setMonitor(const RECT& desktopRect);
    void apply(const InputEvent& event);
    void releaseAll();
    void releaseButtons();  // keys stay as they are
    bool buttonsHeld() const;

private:
    bool connect();
    void move(uint16_t x, uint16_t y);
    int keyMeaning(uint16_t vk);  // the evdev code of a key that arrives by its meaning
    mutable std::mutex mutex_;
    std::unique_ptr<x11::Display> display_;
    std::map<uint16_t, int> meant_;  // keys held that arrived by their meaning, with the key each pressed
    RECT rect_{0, 0, 1, 1};
    unsigned buttons_ = 0;
    char16_t pendingSurrogate_ = 0;
    uint64_t retryAt_ = 0;  // when to try again to reach a desktop that could not be reached
    bool failed_ = false;
};

#else

// Every injected event carries this tag. FeliDesk's own windows ignore tagged input, so a
// remote operator cannot press "Accept", change permissions or edit security settings.
inline constexpr ULONG_PTR kInjectedTag = 0x46454C49;  // "FELI"

class InputInjector {
public:
    // Where the events go; SendInput unless a test replaces it.
    using Sink = std::function<void(INPUT*, UINT)>;
    explicit InputInjector(Sink sink = {}) : sink_(std::move(sink)) {}
    ~InputInjector() { releaseAll(); }
    void setMonitor(const RECT& desktopRect);
    void apply(const InputEvent& event);
    void releaseAll();
    void releaseButtons();  // keys stay as they are
    bool buttonsHeld() const {
        std::lock_guard lock(mutex_);
        return buttons_ != 0;
    }

private:
    void move(uint16_t x, uint16_t y);
    void emit(INPUT* events, UINT count);
    void mouse(DWORD flags, DWORD data = 0, LONG dx = 0, LONG dy = 0);
    void keyboard(uint16_t scan, uint16_t vk, bool extended, bool down);
    void button(int index, bool down);
    void type(wchar_t unit);
    Sink sink_;
    wchar_t pendingSurrogate_ = 0;  // first half of a character outside the basic plane
    mutable std::mutex mutex_;
    RECT rect_{0, 0, 1, 1};
    std::set<uint32_t> keys_;  // scan | extended << 16 | vk << 17
    unsigned buttons_ = 0;
};

// Converts a position on the monitor (0..65535) to SendInput absolute virtual desktop units.
POINT toAbsolute(const RECT& monitor, const RECT& virtualDesktop, uint16_t x, uint16_t y);
#endif  // _WIN32

}  // namespace fd::input
