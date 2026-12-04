#include "input/remote_guard.h"

#include <algorithm>
#include <cstdlib>

namespace fd::input {

void OwnerMouse::event(bool injected, UINT message, POINT at, uint64_t now, std::optional<int> moved) {
    std::lock_guard lock(mutex_);
    const int travelled = message != kMouseMoveMessage ? 0
                          : moved                      ? *moved
                          : pointer_ ? std::max(std::abs(at.x - pointer_->x), std::abs(at.y - pointer_->y))
                                     : 0;
    pointer_ = at;
    if (injected) return;
    const bool holding = ever_ && now - used_ < kHoldMs;
    if (message == kMouseMoveMessage && !holding) {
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

}  // namespace fd::input
