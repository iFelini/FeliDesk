// The Linux injector: the events of the remote viewer become real input events of the X server
// (XTest), as if a mouse and a keyboard were attached.
#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "input/injector.h"
#include "input/keymap.h"
#include "x11/x11_display.h"

namespace fd::input {

InputInjector::InputInjector() = default;
InputInjector::~InputInjector() { releaseAll(); }

bool InputInjector::connect() {
    if (display_ && !display_->lost()) return true;
    if (display_) {
        FD_WARN("remote input: the connection with the desktop was lost; made again");
        display_.reset();
        buttons_ = 0;
        meant_.clear();
    }
    // a desktop that cannot be reached now may be a moment later: tried again, not given up for the session
    const uint64_t now = steadyMs();
    if (now < retryAt_) return false;
    display_ = x11::Display::open();
    if (!display_) {
        retryAt_ = now + 3000;
        if (!failed_) FD_WARN("remote input cannot be applied: no desktop to send it to");  // said once
        failed_ = true;
        return false;
    }
    failed_ = false;
    return true;
}

void InputInjector::setMonitor(const RECT& r) {
    std::lock_guard lock(mutex_);
    rect_ = r;
}

// 0..65535 across the monitor, as pixels of the X screen
void InputInjector::move(uint16_t x, uint16_t y) {
    const double w = std::max<long>(1, rect_.right - rect_.left - 1);
    const double h = std::max<long>(1, rect_.bottom - rect_.top - 1);
    display_->movePointer(static_cast<int>(std::floor(rect_.left + x / 65535.0 * w + 0.5)),
                          static_cast<int>(std::floor(rect_.top + y / 65535.0 * h + 0.5)));
}

// A letter or a sign of a shortcut is the key that writes it on the keyboard here, wherever the layout has
// it: Ctrl+Z is Ctrl+Z on a French keyboard too. The other keys are where every keyboard has them.
int InputInjector::keyMeaning(uint16_t vk) {
    int found = 0;
    if (vk >= 'A' && vk <= 'Z') {
        found = display_->keyWriting(static_cast<unsigned long>('a' + (vk - 'A')));  // the keysym of the small letter
    } else {
        const char* signs = vk == 0xBB ? "+=" : vk == 0xBC ? "," : vk == 0xBD ? "-" : vk == 0xBE ? "." : "";
        for (; *signs && !found; ++signs) found = display_->keyWriting(static_cast<unsigned long>(*signs));
    }
    return found ? found : virtualKeyToEvdev(vk);
}

void InputInjector::apply(const InputEvent& e) {
    std::lock_guard lock(mutex_);
    if (!connect()) return;
    const bool down = (e.flags & kInputDown) != 0;
    switch (static_cast<InputType>(e.type)) {
        case InputType::MouseMove:
            move(e.x, e.y);
            break;
        case InputType::MouseButton:
            if (e.data < 0 || e.data > 4) return;
            if (e.flags & kInputHasPosition) move(e.x, e.y);
            if (down)
                buttons_ |= 1u << e.data;
            else
                buttons_ &= ~(1u << e.data);
            display_->button(e.data, down);
            break;
        case InputType::Wheel:
            if (e.flags & kInputHasPosition) move(e.x, e.y);
            display_->wheel(std::clamp<int>(e.data, -1200, 1200), (e.flags & kInputHorizontal) != 0);
            break;
        case InputType::Key: {
            // by position when the viewer sent a scan code, else by the meaning of the key
            int evdev = 0;
            if (e.scan) {
                evdev = scanToEvdev(e.scan, (e.flags & kInputExtended) != 0);
            } else if (const auto it = meant_.find(e.vk); it != meant_.end()) {
                evdev = it->second;  // the same key to the end, also if the layout changed meanwhile
                if (!down) meant_.erase(it);
            } else {
                evdev = keyMeaning(e.vk);
                if (down && evdev) meant_[e.vk] = evdev;
            }
            if (evdev) display_->key(evdev, down);
            break;
        }
        case InputType::Text: {
            if (!down) break;
            // one UTF-16 unit; a character outside the basic plane comes as two
            const char16_t unit = static_cast<char16_t>(static_cast<uint16_t>(e.data));
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                pendingSurrogate_ = unit;
                break;
            }
            char32_t character = unit;
            if (unit >= 0xDC00 && unit <= 0xDFFF) {
                if (!pendingSurrogate_) break;
                character = 0x10000 + ((static_cast<char32_t>(pendingSurrogate_) - 0xD800) << 10) + (unit - 0xDC00);
            }
            pendingSurrogate_ = 0;
            display_->typeCharacter(character);
            break;
        }
        case InputType::ReleaseAll:
            pendingSurrogate_ = 0;
            display_->releaseAll();
            buttons_ = 0;
            meant_.clear();
            break;
    }
}

void InputInjector::releaseAll() {
    std::lock_guard lock(mutex_);
    pendingSurrogate_ = 0;
    buttons_ = 0;
    meant_.clear();
    if (display_) display_->releaseAll();
}

void InputInjector::releaseButtons() {
    std::lock_guard lock(mutex_);
    if (display_) display_->releaseButtons();
    buttons_ = 0;
}

bool InputInjector::buttonsHeld() const {
    std::lock_guard lock(mutex_);
    return buttons_ != 0;
}

bool yieldToOwner(InputEvent& e) {
    switch (static_cast<InputType>(e.type)) {
        case InputType::MouseMove:
        case InputType::Wheel: return true;
        case InputType::MouseButton:
            if (e.flags & kInputDown) return true;
            e.flags &= static_cast<uint8_t>(~kInputHasPosition);
            return false;
        default: return false;  // the keyboard is not concerned
    }
}

}  // namespace fd::input
