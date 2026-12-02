// Shared clipboard (text and images) on a dedicated thread: with a message-only window on Windows,
// with the X11 selection on Linux.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "core/util.h"

namespace fd::input {

struct ClipboardData {
    std::string text;
    Bytes png;
    bool empty() const { return text.empty() && png.empty(); }
};

inline constexpr size_t kMaxClipboardText = 2 * 1024 * 1024;
inline constexpr size_t kMaxClipboardImage = 4 * 1024 * 1024;

class ClipboardSync {
public:
    explicit ClipboardSync(std::function<void(const ClipboardData&)> changed);
    ~ClipboardSync();
    void apply(ClipboardData data);  // places remote content on the local clipboard

private:
#ifdef _WIN32
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    void onUpdate();
    void write(const ClipboardData& data);
#else
    struct X;
    std::unique_ptr<X> x_;
#endif
    void run();

    std::function<void(const ClipboardData&)> changed_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool started_ = false;
#ifdef _WIN32
    HWND window_ = nullptr;
    std::atomic<DWORD> ownSequence_{0};
#endif
    // Last content seen in either direction; identical content is never bounced back.
    ClipboardData last_;
};

}  // namespace fd::input
