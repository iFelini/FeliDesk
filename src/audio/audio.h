// Remote audio: WASAPI loopback capture and playback, Opus at 48 kHz stereo, 10 ms packets.
#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

#include "core/util.h"

namespace fd::audio {

// Captures what the default output device plays and emits AudioPacketHeader + Opus packets.
class AudioSender {
public:
    explicit AudioSender(std::function<void(const Bytes&)> packet);
    ~AudioSender();

private:
    void run();
    std::function<void(const Bytes&)> packet_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// Plays received packets through a small jitter buffer with packet loss concealment.
class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();
    void push(const uint8_t* data, size_t size);
    void setMuted(bool muted) { muted_ = muted; }
    uint64_t packetsPlayed() const { return played_; }

private:
    void run();
    std::mutex mutex_;
    std::map<uint32_t, Bytes> queue_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> muted_{false};
    std::atomic<uint64_t> played_{0};
    std::thread thread_;
};

}  // namespace fd::audio
