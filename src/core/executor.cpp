#include "core/executor.h"

#ifdef _WIN32
#include <objbase.h>
#endif

#include <future>

#include "core/log.h"

namespace fd {

void Executor::postDelayed(unsigned ms, std::function<void()> task) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        tasks_.emplace(Clock::now() + std::chrono::milliseconds(ms), std::move(task));
    }
    cv_.notify_one();
}

void Executor::invoke(const std::function<void()>& task) {
    if (onThread()) {
        task();
        return;
    }
    auto done = std::make_shared<std::promise<void>>();
    auto future = done->get_future();
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        tasks_.emplace(Clock::now(), [&task, done] {
            task();
            done->set_value();
        });
    }
    cv_.notify_one();
    future.wait();
}

void Executor::stop() {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();
    tasks_.clear();
}

void Executor::run() {
#ifdef _WIN32
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    std::unique_lock lock(mutex_);
    while (true) {
        if (tasks_.empty()) {
            if (stopping_) break;
            cv_.wait(lock);
            continue;
        }
        auto it = tasks_.begin();
        if (it->first > Clock::now()) {
            if (stopping_) break;  // pending timers are dropped on shutdown
            auto when = it->first;
            cv_.wait_until(lock, when);
            continue;
        }
        auto task = std::move(it->second);
        tasks_.erase(it);
        lock.unlock();
        try {
            task();
        } catch (const std::exception& e) {
            FD_ERROR("task failed: {}", e.what());
        }
        task = nullptr;
        lock.lock();
    }
    lock.unlock();
#ifdef _WIN32
    CoUninitialize();
#endif
}

}  // namespace fd
