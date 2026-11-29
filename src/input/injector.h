// Applies remote mouse and keyboard events with the official SendInput API.
#pragma once
#include <functional>
#include <mutex>
#include <set>

#include <windows.h>

#include "session/protocol.h"

namespace fd::input {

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

// What the viewer may still do with the mouse while its owner is using it: nothing but let
// go of a button, where the pointer is. True if the event must be dropped.
bool yieldToOwner(InputEvent& event);

// Converts a position on the monitor (0..65535) to SendInput absolute virtual desktop units.
POINT toAbsolute(const RECT& monitor, const RECT& virtualDesktop, uint16_t x, uint16_t y);

}  // namespace fd::input
