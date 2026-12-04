// Remote audio on Linux through PulseAudio (which PipeWire also speaks): what the default output
// plays is captured from its "monitor", Opus at 48 kHz stereo in 10 ms packets, as on Windows;
// received packets are played through a small jitter buffer with packet loss concealment.
//
// The asynchronous API is used on purpose: a blocking read or write cannot be interrupted, and
// a sound server that stops delivering data would keep the program from ever ending a session.
// Every wait here is at most a few tens of milliseconds long.
#include <opus.h>
#include <pulse/pulseaudio.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <thread>

#include "audio/apps.h"
#include "audio/audio.h"
#include "core/log.h"
#include "session/protocol.h"

namespace fd::audio {
namespace {

constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr int kFrames = 480;  // 10 ms
constexpr size_t kChunkBytes = kFrames * kChannels * sizeof(float);

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

pa_sample_spec format() {
    pa_sample_spec spec{};
    spec.format = PA_SAMPLE_FLOAT32LE;
    spec.rate = kRate;
    spec.channels = kChannels;
    return spec;
}

// One connection to the sound server with one stream, driven from the thread that owns it.
class PulseStream {
public:
    ~PulseStream() { close(); }

    // `record`: from the monitor of the default output; else playback to it. `error` says why not.
    bool open(bool record, const pa_buffer_attr& attr, std::string& error) {
        loop_ = pa_mainloop_new();
        if (!loop_) return fail(error, "no main loop");
        context_ = pa_context_new(pa_mainloop_get_api(loop_), "FeliDesk");
        if (!context_) return fail(error, "no context");
        pa_context_set_state_callback(context_, [](pa_context*, void* self) { static_cast<PulseStream*>(self)->check(); }, this);
        if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0)
            return fail(error, pa_strerror(pa_context_errno(context_)));
        if (!waitFor([this] { return pa_context_get_state(context_) == PA_CONTEXT_READY; }, 3000))
            return fail(error, "the sound server does not answer");
        const pa_sample_spec spec = format();
        stream_ = pa_stream_new(context_, "remote audio", &spec, nullptr);
        if (!stream_) return fail(error, pa_strerror(pa_context_errno(context_)));
        pa_stream_set_state_callback(stream_, [](pa_stream*, void* self) { static_cast<PulseStream*>(self)->check(); }, this);
        if (record) {
            pa_stream_set_read_callback(stream_, [](pa_stream*, size_t n, void* self) { static_cast<PulseStream*>(self)->read(n); }, this);
            // the monitor of whatever the default output is: everything this computer plays
            if (pa_stream_connect_record(stream_, "@DEFAULT_MONITOR@", &attr, PA_STREAM_ADJUST_LATENCY) < 0)
                return fail(error, pa_strerror(pa_context_errno(context_)));
        } else {
            pa_stream_set_write_callback(stream_, [](pa_stream*, size_t n, void* self) { static_cast<PulseStream*>(self)->write(n); }, this);
            if (pa_stream_connect_playback(stream_, nullptr, &attr, PA_STREAM_ADJUST_LATENCY, nullptr, nullptr) < 0)
                return fail(error, pa_strerror(pa_context_errno(context_)));
        }
        if (!waitFor([this] { return pa_stream_get_state(stream_) == PA_STREAM_READY; }, 3000))
            return fail(error, "the audio stream does not start");
        return true;
    }

    // Lets the server and the callbacks work for at most `ms`. False once the connection is gone.
    bool run(int ms) {
        if (!loop_ || failed_) return false;
        if (pa_mainloop_prepare(loop_, static_cast<pa_usec_t>(ms) * 1000) < 0) return false;
        if (pa_mainloop_poll(loop_) < 0 && errno != EINTR) return false;
        if (pa_mainloop_dispatch(loop_) < 0) return false;
        check();
        return !failed_;
    }

    pa_stream* stream() const { return stream_; }
    std::function<void(const uint8_t*, size_t)> onData;  // record: what was captured
    std::function<void(size_t)> onSpace;                 // playback: room for this many bytes

private:
    bool fail(std::string& error, const char* why) {
        error = why ? why : "audio error";
        close();
        return false;
    }
    template <class F>
    bool waitFor(F&& ready, int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            if (!run(20)) return false;
            if (ready()) return true;
        }
        return ready();
    }
    void check() {
        if (context_) {
            const auto s = pa_context_get_state(context_);
            if (s == PA_CONTEXT_FAILED || s == PA_CONTEXT_TERMINATED) failed_ = true;
        }
        if (stream_) {
            const auto s = pa_stream_get_state(stream_);
            if (s == PA_STREAM_FAILED || s == PA_STREAM_TERMINATED) failed_ = true;
        }
    }
    void read(size_t) {
        const void* data = nullptr;
        size_t bytes = 0;
        while (pa_stream_readable_size(stream_) > 0 && pa_stream_peek(stream_, &data, &bytes) >= 0 && bytes > 0) {
            if (data && onData) onData(static_cast<const uint8_t*>(data), bytes);  // a hole has no data: skipped
            pa_stream_drop(stream_);
        }
    }
    void write(size_t bytes) {
        if (onSpace) onSpace(bytes);
    }
    void close() {
        if (stream_) {
            pa_stream_set_read_callback(stream_, nullptr, nullptr);
            pa_stream_set_write_callback(stream_, nullptr, nullptr);
            pa_stream_set_state_callback(stream_, nullptr, nullptr);
            pa_stream_disconnect(stream_);
            pa_stream_unref(stream_);
            stream_ = nullptr;
        }
        if (context_) {
            pa_context_set_state_callback(context_, nullptr, nullptr);
            pa_context_disconnect(context_);
            pa_context_unref(context_);
            context_ = nullptr;
        }
        if (loop_) {
            pa_mainloop_free(loop_);
            loop_ = nullptr;
        }
    }

    pa_mainloop* loop_ = nullptr;
    pa_context* context_ = nullptr;
    pa_stream* stream_ = nullptr;
    bool failed_ = false;
};

}  // namespace

AudioSender::AudioSender(std::function<void(const Bytes&)> packet) : packet_(std::move(packet)) {
    thread_ = std::thread([this] { run(); });
}

AudioSender::~AudioSender() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void AudioSender::setMix(std::map<std::string, float> gains) {
    std::erase_if(gains, [](const auto& g) { return g.second >= 0.999f; });
    const bool mixing = !gains.empty() && appCaptureSupported();
    std::lock_guard lock(mutex_);
    gains_ = std::move(gains);
    mixing_ = mixing;
}

void AudioSender::run() {
    int error = 0;
    OpusEncoder* encoder = opus_encoder_create(kRate, kChannels, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
    if (!encoder) {
        FD_ERROR("cannot create Opus encoder: {}", error);
        return;
    }
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(128000));
    opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(encoder, OPUS_SET_PACKET_LOSS_PERC(5));
    uint32_t sequence = 0;
    int silent = 0;
    const Emit emit = [&](const float* pcm) {
        const bool quiet = std::all_of(pcm, pcm + kFrames * kChannels, [](float v) { return std::fabs(v) < 1e-5f; });
        silent = quiet ? silent + 1 : 0;
        if (silent > 100) return;  // do not stream long silences
        Bytes packet(sizeof(AudioPacketHeader) + 1500);
        const int n = opus_encode_float(encoder, pcm, kFrames, packet.data() + sizeof(AudioPacketHeader), 1500);
        if (n <= 0) return;
        AudioPacketHeader h{'A', 0, kFrames, sequence++};
        std::memcpy(packet.data(), &h, sizeof h);
        packet.resize(sizeof h + static_cast<size_t>(n));
        packet_(packet);
    };
    while (!stop_) {
        if (mixing_)
            runMixer(emit);
        else
            runDevice(emit);
    }
    opus_encoder_destroy(encoder);
}

// Everything the default output plays.
void AudioSender::runDevice(const Emit& emit) {
    PulseStream in;
    std::vector<uint8_t> fifo;
    in.onData = [&](const uint8_t* data, size_t size) {
        fifo.insert(fifo.end(), data, data + size);
        while (fifo.size() >= kChunkBytes) {
            float pcm[kFrames * kChannels];
            std::memcpy(pcm, fifo.data(), kChunkBytes);
            fifo.erase(fifo.begin(), fifo.begin() + static_cast<long>(kChunkBytes));
            emit(pcm);
        }
    };
    pa_buffer_attr attr{};
    attr.maxlength = static_cast<uint32_t>(-1);
    attr.tlength = attr.prebuf = attr.minreq = static_cast<uint32_t>(-1);
    attr.fragsize = static_cast<uint32_t>(kChunkBytes);  // one packet at a time: low delay
    std::string why;
    if (!in.open(true, attr, why)) {
        if (!captureReported_) FD_WARN("audio capture: {}", why);
        captureReported_ = true;
        for (int i = 0; i < 100 && !stop_ && !mixing_; ++i) sleepMs(20);
        return;
    }
    captureReported_ = false;
    while (!stop_ && !mixing_ && in.run(40)) {
    }
    if (!stop_ && !mixing_) FD_WARN("audio capture: the connection to the sound server ended");
}

// The applications one by one, each at the volume the person watching chose. A muted one is
// not captured at all.
void AudioSender::runMixer(const Emit& emit) {
    struct Source {
        std::string app;
        std::unique_ptr<AppCapture> capture;
        MixSource buffer;
    };
    std::map<uint32_t, Source> sources;  // by stream
    std::map<uint32_t, uint64_t> refused;
    std::map<std::string, float> gains;
    auto gainOf = [&](const std::string& app) {
        auto it = gains.find(app);
        return it == gains.end() ? 1.0f : it->second;
    };
    uint64_t refreshed = 0;
    uint64_t start = steadyUs(), produced = 0;
    while (!stop_ && mixing_) {
        sleepMs(5);
        bool changed = false;
        {
            std::lock_guard lock(mutex_);
            if (gains != gains_) gains = gains_, changed = true;
        }
        if (changed || steadyMs() - refreshed > 1000) {
            refreshed = steadyMs();
            std::map<uint32_t, std::string> wanted;
            for (const auto& app : listApps(false))
                if (gainOf(app.id) > 0.0f)
                    for (uint32_t stream : app.processes) wanted[stream] = app.id;
            std::erase_if(sources, [&](const auto& s) {
                auto it = wanted.find(s.first);
                return it == wanted.end() || it->second != s.second.app;
            });
            for (const auto& [stream, app] : wanted) {
                if (sources.count(stream)) continue;
                if (auto it = refused.find(stream); it != refused.end() && refreshed - it->second < 10000) continue;
                if (auto capture = AppCapture::open(stream))
                    sources[stream] = {app, std::move(capture), {}};
                else
                    refused[stream] = refreshed;
            }
        }
        std::erase_if(sources, [](auto& s) { return !s.second.capture->read(s.second.buffer.samples); });
        const uint64_t due = (steadyUs() - start) * kRate / 1'000'000;
        if (due > produced + kFrames * 10) produced = due - kFrames;  // after a stall, do not catch up
        while (due >= produced + kFrames) {
            float pcm[kFrames * kChannels] = {};
            for (auto& [_, s] : sources) mixInto(s.buffer, gainOf(s.app), pcm, kFrames);
            for (float& v : pcm) v = std::clamp(v, -1.0f, 1.0f);
            emit(pcm);
            produced += kFrames;
        }
    }
}

AudioPlayer::AudioPlayer() { thread_ = std::thread([this] { run(); }); }

AudioPlayer::~AudioPlayer() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void AudioPlayer::push(const uint8_t* data, size_t size) {
    if (size <= sizeof(AudioPacketHeader) || size > 2000) return;
    AudioPacketHeader h;
    std::memcpy(&h, data, sizeof h);
    if (h.magic != 'A' || h.samples != kFrames) return;
    std::lock_guard lock(mutex_);
    queue_[h.sequence] = Bytes(data + sizeof h, data + size);
    while (queue_.size() > 50) queue_.erase(queue_.begin());
}

void AudioPlayer::run() {
    int error = 0;
    OpusDecoder* decoder = opus_decoder_create(kRate, kChannels, &error);
    if (!decoder) return;
    bool reported = false;
    while (!stop_) {
        PulseStream out;
        uint32_t next = 0;
        bool playing = false;
        // fills the room the server asks for: with packets when there are, with silence when not
        out.onSpace = [&](size_t room) {
            while (room >= kChunkBytes) {
                float pcm[kFrames * kChannels] = {};
                Bytes packet;
                bool conceal = false, have = false;
                {
                    std::lock_guard lock(mutex_);
                    if (!playing && queue_.size() >= 3) {  // 30 ms cushion before starting
                        next = queue_.begin()->first;
                        playing = true;
                    }
                    if (playing) {
                        // too far behind: drop the oldest audio to bound latency
                        while (queue_.size() > 12) {
                            queue_.erase(queue_.begin());
                            next = queue_.begin()->first;
                        }
                        while (!queue_.empty() && static_cast<int32_t>(queue_.begin()->first - next) < 0) queue_.erase(queue_.begin());
                        if (queue_.empty()) {
                            playing = false;
                        } else if (queue_.begin()->first == next) {
                            packet = std::move(queue_.begin()->second);
                            queue_.erase(queue_.begin());
                            have = true;
                            ++next;
                        } else if (queue_.begin()->first - next > 20) {
                            next = queue_.begin()->first;
                        } else {
                            conceal = have = true;
                            ++next;
                        }
                    }
                }
                if (have) {
                    const int n = opus_decode_float(decoder, conceal ? nullptr : packet.data(),
                                                    conceal ? 0 : static_cast<opus_int32>(packet.size()), pcm, kFrames, 0);
                    if (n > 0) {
                        const float gain = muted_ ? 0.0f : gain_.load();
                        for (int i = 0; i < n * kChannels; ++i) pcm[i] *= gain;
                        ++played_;
                    } else {
                        std::memset(pcm, 0, sizeof pcm);
                    }
                }  // else: silence, so that the stream never runs dry and has to start again
                if (pa_stream_write(out.stream(), pcm, kChunkBytes, nullptr, 0, PA_SEEK_RELATIVE) < 0) return;
                room -= kChunkBytes;
            }
        };
        pa_buffer_attr attr{};
        attr.maxlength = static_cast<uint32_t>(-1);
        attr.tlength = static_cast<uint32_t>(kChunkBytes * 4);  // about 40 ms ahead
        attr.prebuf = static_cast<uint32_t>(kChunkBytes * 2);
        attr.minreq = static_cast<uint32_t>(kChunkBytes);
        attr.fragsize = static_cast<uint32_t>(-1);
        std::string why;
        if (!out.open(false, attr, why)) {
            if (!reported) FD_WARN("audio playback: {}", why);
            reported = true;
            for (int i = 0; i < 100 && !stop_; ++i) sleepMs(20);
            continue;
        }
        reported = false;
        while (!stop_ && out.run(40)) {
        }
        if (!stop_) FD_WARN("audio playback: the connection to the sound server ended");
    }
    opus_decoder_destroy(decoder);
}

}  // namespace fd::audio
