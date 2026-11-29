// Applies remote mouse and keyboard events with the official SendInput API.
#pragma once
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
    ~InputInjector() { releaseAll(); }
    void setMonitor(const RECT& desktopRect);
    void apply(const InputEvent& event);
    void releaseAll();
    // Moves the pointer to the position carried by an event, without pressing anything.
    void moveTo(uint16_t x, uint16_t y) {
        std::lock_guard lock(mutex_);
        move(x, y);
    }
    bool buttonsHeld() const {
        std::lock_guard lock(mutex_);
        return buttons_ != 0;
    }

private:
    void move(uint16_t x, uint16_t y);
    mutable std::mutex mutex_;
    RECT rect_{0, 0, 1, 1};
    std::set<uint32_t> keys_;  // scan | extended << 16 | vk << 17
    unsigned buttons_ = 0;
};

// Converts a position on the monitor (0..65535) to SendInput absolute virtual desktop units.
POINT toAbsolute(const RECT& monitor, const RECT& virtualDesktop, uint16_t x, uint16_t y);

}  // namespace fd::input
