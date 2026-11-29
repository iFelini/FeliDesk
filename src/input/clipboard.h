// Shared clipboard (text and images) on a dedicated thread with a message-only window.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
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
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    void run();
    void onUpdate();
    void write(const ClipboardData& data);

    std::function<void(const ClipboardData&)> changed_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable ready_;
    HWND window_ = nullptr;
    bool started_ = false;
    std::atomic<DWORD> ownSequence_{0};
    // Last content seen in either direction; identical content is never bounced back.
    ClipboardData last_;
};

}  // namespace fd::input
