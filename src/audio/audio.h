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
// With a mix, each application is captured on its own and scaled: only what is sent changes,
// never what is heard on this computer.
class AudioSender {
public:
    explicit AudioSender(std::function<void(const Bytes&)> packet);
    ~AudioSender();
    // Gain 0..1 per application id (see apps.h); applications not named are sent as they are.
    void setMix(std::map<std::string, float> gains);

private:
    using Emit = std::function<void(const float*)>;  // 10 ms of stereo
    void run();
    void runDevice(const Emit& emit);
    void runMixer(const Emit& emit);
    std::function<void(const Bytes&)> packet_;
    std::mutex mutex_;
    std::map<std::string, float> gains_;
    std::atomic<bool> mixing_{false};
    std::atomic<bool> stop_{false};
#ifndef _WIN32
    bool captureReported_ = false;  // a failure to capture is logged once
#endif
    std::thread thread_;
};

// Plays received packets through a small jitter buffer with packet loss concealment.
class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();
    void push(const uint8_t* data, size_t size);
    void setMuted(bool muted) { muted_ = muted; }
    void setGain(float gain) { gain_ = gain; }  // 0..1, the listener's own volume
    float gain() const { return gain_; }
    uint64_t packetsPlayed() const { return played_; }

private:
    void run();
    std::mutex mutex_;
    std::map<uint32_t, Bytes> queue_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> muted_{false};
    std::atomic<float> gain_{1.0f};
    std::atomic<uint64_t> played_{0};
    std::thread thread_;
};

}  // namespace fd::audio
