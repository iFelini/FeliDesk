// A single worker thread running queued (optionally delayed) tasks in order.
// All connection and session state is mutated on this thread.
#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

namespace fd {

class Executor {
public:
    Executor() : thread_([this] { run(); }) {}
    ~Executor() { stop(); }
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;

    void post(std::function<void()> task) { postDelayed(0, std::move(task)); }
    void postDelayed(unsigned ms, std::function<void()> task);
    // Runs the task on the worker thread and waits for it (runs inline when already there).
    void invoke(const std::function<void()>& task);
    void stop();
    bool onThread() const { return std::this_thread::get_id() == thread_.get_id(); }

private:
    using Clock = std::chrono::steady_clock;
    void run();
    std::mutex mutex_;
    std::condition_variable cv_;
    std::multimap<Clock::time_point, std::function<void()>> tasks_;
    bool stopping_ = false;
    std::thread thread_;
};

}  // namespace fd
