#include "video/rate_control.h"

#include <algorithm>

namespace fd::video {
namespace {

// With a viewer that confirms frames. The delay video may add to the path before the sender
// waits, and the queueing delay above which the rate comes down or below which it may go up.
constexpr uint64_t kBudgetUs = 30'000;
constexpr uint64_t kHighDelayUs = 25'000;
constexpr uint64_t kLowDelayUs = 10'000;
constexpr uint64_t kSevereDelayUs = 150'000;  // far too much: no waiting before the next step
constexpr size_t kSmallestWindow = 24 * 1024;
constexpr uint64_t kPeriodUs = 200'000;
constexpr uint64_t kBasePeriodUs = 10'000'000;
constexpr uint64_t kGivenUpUs = 3'000'000;  // a frame not confirmed by now never will be
// Until the path has shown that it carries more, no more is sent ahead than this rate would.
constexpr int kUntriedRate = 3'000'000;
// With a silent viewer.
constexpr uint64_t kLegacyPeriodUs = 500'000;

}  // namespace

void RateController::setRange(int minimum, int maximum) {
    std::lock_guard lock(mutex_);
    minimum_ = minimum;
    maximum_ = std::max(minimum, maximum);
    // a viewer that confirms lets the top be found from the middle, rather than from above it
    const int first = feedback_ ? maximum_ / 2 : maximum_ / 4 * 3;
    rate_ = std::clamp(rate_ ? rate_ : first, minimum_, maximum_);
}

void RateController::forget() {
    std::lock_guard lock(mutex_);
    rate_ = ceiling_ = 0;
}

int RateController::bitrate() const {
    std::lock_guard lock(mutex_);
    return rate_;
}

bool RateController::feedback() const {
    std::lock_guard lock(mutex_);
    return feedback_;
}

uint64_t RateController::base() const {
    const uint64_t lowest = std::min(base_[0], base_[1]);
    return lowest == UINT64_MAX ? 100'000 : lowest;
}

size_t RateController::window() const {
    // after a quiet spell the line may be far slower than the rate: grow with what gets through
    const uint64_t shown = std::max(fastest_[0], fastest_[1]);
    const uint64_t trusted = std::min<uint64_t>(rate_, std::max<uint64_t>(kUntriedRate, shown * 3 / 2));
    const double bytes = trusted / 8.0 * (base() + kBudgetUs) / 1e6;
    return std::max(kSmallestWindow, static_cast<size_t>(bytes));
}

bool RateController::maySend(uint64_t now, size_t queued) {
    std::lock_guard lock(mutex_);
    if (!feedback_) {
        // pings far too slow: almost nothing until what is queued has gone
        if (drain_ && !flight_.empty() && now < flight_.back().at + 500'000) return false;
        if (queued <= std::max<size_t>(256 * 1024, static_cast<size_t>(rate_) / 8 / 6)) return true;
        loss_ = true;  // the network cannot keep up: skip this frame
        return false;
    }
    while (!flight_.empty() && now > flight_.front().at + kGivenUpUs) {
        flying_ -= flight_.front().bytes;
        flight_.pop_front();
        loss_ = true;
    }
    // one frame may always follow another, however large they are
    if (flight_.size() < 2 || flying_ < window()) return true;
    return false;
}

void RateController::sent(uint32_t frame, size_t bytes, uint64_t now) {
    std::lock_guard lock(mutex_);
    flight_.push_back({frame, bytes, now});
    flying_ += bytes;
    offered_ += bytes;
    // a silent viewer confirms nothing: only the latest are remembered, for if it starts to
    while (flight_.size() > 256) {
        flying_ -= flight_.front().bytes;
        flight_.pop_front();
    }
}

void RateController::received(uint32_t frame, uint64_t now) {
    std::lock_guard lock(mutex_);
    // a viewer that confirms: begin from the middle and find the top, rather than from above it
    if (!feedback_) rate_ = std::min(rate_, std::max(minimum_, maximum_ / 2));
    feedback_ = true;
    // what was sent before it has arrived too, or is lost: either way it is on its way no more
    while (!flight_.empty() && static_cast<int32_t>(flight_.front().id - frame) <= 0) {
        const Frame f = flight_.front();
        flight_.pop_front();
        flying_ -= f.bytes;
        arrived_.emplace_back(now, f.bytes);
        if (f.id != frame || now < f.at) continue;
        const uint64_t trip = now - f.at;
        if (now >= baseSince_ + kBasePeriodUs) {
            base_[1] = base_[0];
            base_[0] = UINT64_MAX;
            baseSince_ = now;
        }
        base_[0] = std::min(base_[0], trip);
        // beyond the empty path and the time the frame itself takes at this rate, it queued
        const uint64_t own = base() + (rate_ ? f.bytes * 8'000'000ull / rate_ : 0);
        delay_ = std::min(delay_, trip > own ? trip - own : 0);
    }
    while (!arrived_.empty() && now > arrived_.front().first + 1'000'000) arrived_.pop_front();
    const uint64_t span = std::clamp<uint64_t>(base() * 2, 150'000, 600'000);
    uint64_t bytes = 0;
    for (const auto& [at, size] : arrived_)
        if (now < at + span) bytes += size;
    if (now >= fastestSince_ + kBasePeriodUs / 2) {
        fastest_[1] = fastest_[0];
        fastest_[0] = 0;
        fastestSince_ = now;
    }
    fastest_[0] = std::max(fastest_[0], bytes * 8'000'000 / span);
}

void RateController::lost() {
    std::lock_guard lock(mutex_);
    loss_ = true;
}

void RateController::slowPing(int extraMs) {
    std::lock_guard lock(mutex_);
    if (feedback_) return;
    if (extraMs > 250) loss_ = true;
    drain_ = extraMs > 600;
}

bool RateController::update(uint64_t now) {
    std::lock_guard lock(mutex_);
    const uint64_t period = feedback_ ? kPeriodUs : kLegacyPeriodUs;
    if (!rate_ || now < updated_ + period) return false;
    const uint64_t elapsed = updated_ ? now - updated_ : period;
    updated_ = now;
    const int before = rate_;
    if (!feedback_) {
        if (loss_) {
            rate_ = std::max(minimum_, rate_ / 4 * 3);
            calmFrom_ = now + 2'000'000;
        } else if (now > calmFrom_) {
            rate_ = std::min(maximum_, rate_ + rate_ / 12 + 100'000);
        }
    } else {
        // nothing confirmed for long, with frames on their way: they are stuck somewhere
        // a large frame on a slow line is not stuck while it is merely being sent
        const uint64_t itsTime = flight_.empty() || !rate_ ? 0 : flight_.front().bytes * 8'000'000ull / rate_;
        const bool stalled =
            delay_ == UINT64_MAX && !flight_.empty() && now > flight_.front().at + base() + 400'000 + itsTime;
        const bool queueing = delay_ != UINT64_MAX && delay_ > kHighDelayUs;
        if (loss_ || stalled || queueing) {
            // one step at a time: the effect of the last shows only after a round trip
            const bool severe = delay_ != UINT64_MAX && delay_ > kSevereDelayUs;
            if (now >= cut_ + (severe ? base() : std::max<uint64_t>(400'000, base() * 2))) {
                uint64_t bytes = 0;
                for (const auto& [at, size] : arrived_)
                    if (now <= at + 600'000) bytes += size;
                const double delivered = bytes * 8 / 0.6;
                double next = rate_ * 0.85;
                // when the path is full, what gets through is what it can carry
                if (delivered > rate_ * (severe ? 0.1 : 0.3)) next = std::min(next, delivered * 0.85);
                ceiling_ = rate_;
                rate_ = std::max(minimum_, static_cast<int>(next));
                cut_ = now;
                calmFrom_ = now + 1'000'000;
            }
        } else if (now > calmFrom_ && (delay_ == UINT64_MAX || delay_ < kLowDelayUs)) {
            // faster while the rate is really used and below where the path last filled up
            const bool used = offered_ * 8e6 / elapsed > rate_ * 0.5;
            const double step = !ceiling_ || rate_ < ceiling_ * 0.85 ? 1.08 : 1.02;
            if (used)
                rate_ = std::min(maximum_, static_cast<int>(rate_ * step) + 20'000);
            else if (rate_ < ceiling_ / 10 * 9)  // a quiet screen: back slowly to near what the path took
                rate_ = std::min(maximum_, static_cast<int>(rate_ * 1.015) + 10'000);
        }
    }
    loss_ = false;
    delay_ = UINT64_MAX;
    offered_ = 0;
    return rate_ != before;
}

}  // namespace fd::video
