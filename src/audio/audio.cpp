#include "audio/audio.h"
#include "audio/apps.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <opus.h>

#include <algorithm>
#include <cmath>
#include <deque>

#include "core/log.h"
#include "session/protocol.h"

namespace fd::audio {
namespace {

constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr int kFrames = 480;  // 10 ms

WAVEFORMATEXTENSIBLE floatFormat() {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = kChannels;
    f.Format.nSamplesPerSec = kRate;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = kChannels * 4;
    f.Format.nAvgBytesPerSec = kRate * kChannels * 4;
    f.Format.cbSize = sizeof(f) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    static const GUID ieeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
    f.SubFormat = ieeeFloat;
    return f;
}

struct Endpoint {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    std::wstring id;

    void open(DWORD flags, REFERENCE_TIME duration) {
        checkHr(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
                "audio enumerator");
        checkHr(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device), "no audio output device");
        id = deviceId(device.Get());
        checkHr(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(client.GetAddressOf())),
                "activate audio");
        auto format = floatFormat();
        checkHr(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                   flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                       AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                   duration, 0, &format.Format, nullptr),
                "initialise audio");
    }
    static std::wstring deviceId(IMMDevice* d) {
        LPWSTR raw = nullptr;
        std::wstring out;
        if (SUCCEEDED(d->GetId(&raw))) out = raw;
        CoTaskMemFree(raw);
        return out;
    }
    bool stillDefault() const {
        ComPtr<IMMDevice> now;
        return SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &now)) && deviceId(now.Get()) == id;
    }
};

struct AudioThread {
    AudioThread() {
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD index = 0;
        task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
    }
    ~AudioThread() {
        if (task) AvRevertMmThreadCharacteristics(task);
        CoUninitialize();
    }
    HANDLE task = nullptr;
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
    AudioThread mmcss;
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
        const bool quiet =
            std::all_of(pcm, pcm + kFrames * kChannels, [](float v) { return std::fabs(v) < 1e-5f; });
        silent = quiet ? silent + 1 : 0;
        if (silent > 100) return;  // do not stream long silences
        Bytes packet(sizeof(AudioPacketHeader) + 1500);
        const int n = opus_encode_float(encoder, pcm, kFrames, packet.data() + sizeof(AudioPacketHeader), 1500);
        if (n <= 0) return;
        AudioPacketHeader h{'A', 0, kFrames, sequence++};
        memcpy(packet.data(), &h, sizeof h);
        packet.resize(sizeof h + n);
        packet_(packet);
    };
    while (!stop_) {
        try {
            if (mixing_)
                runMixer(emit);
            else
                runDevice(emit);
        } catch (const std::exception& e) {
            FD_WARN("audio capture: {}", e.what());
            for (int i = 0; i < 100 && !stop_; ++i) Sleep(20);
        }
    }
    opus_encoder_destroy(encoder);
}

// Everything the default output plays.
void AudioSender::runDevice(const Emit& emit) {
    Endpoint endpoint;
    endpoint.open(AUDCLNT_STREAMFLAGS_LOOPBACK, 2'000'000);
    ComPtr<IAudioCaptureClient> capture;
    checkHr(endpoint.client->GetService(IID_PPV_ARGS(&capture)), "capture service");
    checkHr(endpoint.client->Start(), "start capture");
    std::vector<float> fifo;
    uint64_t checked = steadyMs();
    while (!stop_ && !mixing_) {
        Sleep(5);
        UINT32 next = 0;
        checkHr(capture->GetNextPacketSize(&next), "capture");
        while (next) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            checkHr(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), "capture buffer");
            const size_t samples = static_cast<size_t>(frames) * kChannels;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                fifo.insert(fifo.end(), samples, 0.0f);
            else
                fifo.insert(fifo.end(), reinterpret_cast<float*>(data), reinterpret_cast<float*>(data) + samples);
            capture->ReleaseBuffer(frames);
            checkHr(capture->GetNextPacketSize(&next), "capture");
        }
        size_t used = 0;
        for (; fifo.size() - used >= kFrames * kChannels; used += kFrames * kChannels) emit(fifo.data() + used);
        fifo.erase(fifo.begin(), fifo.begin() + used);
        if (steadyMs() - checked > 1000) {
            checked = steadyMs();
            if (!endpoint.stillDefault()) break;  // follow the default output device
        }
    }
    endpoint.client->Stop();
}

// The applications one by one, each at the volume the person watching chose. A muted one is
// not captured at all.
void AudioSender::runMixer(const Emit& emit) {
    struct Source {
        std::string app;
        std::unique_ptr<AppCapture> capture;
        MixSource buffer;
    };
    std::map<uint32_t, Source> sources;  // by process
    std::map<uint32_t, uint64_t> refused;
    std::map<std::string, float> gains;
    auto gainOf = [&](const std::string& app) {
        auto it = gains.find(app);
        return it == gains.end() ? 1.0f : it->second;
    };
    uint64_t refreshed = 0;
    uint64_t start = steadyUs(), produced = 0;
    while (!stop_ && mixing_) {
        Sleep(5);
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
                    for (uint32_t pid : app.processes) wanted[pid] = app.id;
            std::erase_if(sources, [&](const auto& s) {
                auto it = wanted.find(s.first);
                return it == wanted.end() || it->second != s.second.app;
            });
            for (const auto& [pid, app] : wanted) {
                if (sources.count(pid)) continue;
                if (auto it = refused.find(pid); it != refused.end() && refreshed - it->second < 10000) continue;
                if (auto capture = AppCapture::open(pid))
                    sources[pid] = {app, std::move(capture), {}};
                else
                    refused[pid] = refreshed;
            }
        }
        std::erase_if(sources, [](auto& s) { return !s.second.capture->read(s.second.buffer.samples); });
        uint64_t due = (steadyUs() - start) * kRate / 1'000'000;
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
    memcpy(&h, data, sizeof h);
    if (h.magic != 'A' || h.samples != kFrames) return;
    std::lock_guard lock(mutex_);
    queue_[h.sequence] = Bytes(data + sizeof h, data + size);
    while (queue_.size() > 50) queue_.erase(queue_.begin());
}

void AudioPlayer::run() {
    AudioThread mmcss;
    int error = 0;
    OpusDecoder* decoder = opus_decoder_create(kRate, kChannels, &error);
    if (!decoder) return;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (!stop_) {
        try {
            Endpoint endpoint;
            endpoint.open(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200'000);
            checkHr(endpoint.client->SetEventHandle(event), "audio event");
            UINT32 size = 0;
            checkHr(endpoint.client->GetBufferSize(&size), "buffer size");
            ComPtr<IAudioRenderClient> render;
            checkHr(endpoint.client->GetService(IID_PPV_ARGS(&render)), "render service");
            checkHr(endpoint.client->Start(), "start playback");
            std::deque<float> fifo;
            uint32_t next = 0;
            bool playing = false;
            uint64_t checked = steadyMs();
            float pcm[kFrames * kChannels];
            while (!stop_) {
                WaitForSingleObject(event, 50);
                UINT32 padding = 0;
                checkHr(endpoint.client->GetCurrentPadding(&padding), "padding");
                const UINT32 room = size - padding;
                while (fifo.size() < static_cast<size_t>(room) * kChannels) {
                    Bytes packet;
                    bool conceal = false;
                    {
                        std::lock_guard lock(mutex_);
                        if (!playing) {
                            if (queue_.size() < 3) break;  // 30 ms cushion before starting
                            next = queue_.begin()->first;
                            playing = true;
                        }
                        // too far behind: drop the oldest audio to bound latency
                        while (queue_.size() > 12) {
                            queue_.erase(queue_.begin());
                            next = queue_.begin()->first;
                        }
                        while (!queue_.empty() && static_cast<int32_t>(queue_.begin()->first - next) < 0)
                            queue_.erase(queue_.begin());
                        if (queue_.empty()) {
                            playing = false;
                            break;
                        }
                        if (queue_.begin()->first == next) {
                            packet = std::move(queue_.begin()->second);
                            queue_.erase(queue_.begin());
                        } else if (queue_.begin()->first - next > 20) {
                            next = queue_.begin()->first;
                            continue;
                        } else {
                            conceal = true;
                        }
                        ++next;
                    }
                    const int n = opus_decode_float(decoder, conceal ? nullptr : packet.data(),
                                                    conceal ? 0 : static_cast<opus_int32>(packet.size()), pcm, kFrames,
                                                    0);
                    if (n > 0) {
                        fifo.insert(fifo.end(), pcm, pcm + static_cast<size_t>(n) * kChannels);
                        ++played_;
                    }
                }
                const UINT32 frames = std::min<UINT32>(room, static_cast<UINT32>(fifo.size() / kChannels));
                if (frames) {
                    BYTE* out = nullptr;
                    checkHr(render->GetBuffer(frames, &out), "render buffer");
                    auto f = reinterpret_cast<float*>(out);
                    const float gain = gain_;
                    std::transform(fifo.begin(), fifo.begin() + frames * kChannels, f,
                                   [gain](float v) { return v * gain; });
                    fifo.erase(fifo.begin(), fifo.begin() + frames * kChannels);
                    render->ReleaseBuffer(frames, muted_ ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
                }
                if (steadyMs() - checked > 1000) {
                    checked = steadyMs();
                    if (!endpoint.stillDefault()) break;
                }
            }
            endpoint.client->Stop();
        } catch (const std::exception& e) {
            FD_WARN("audio playback: {}", e.what());
            for (int i = 0; i < 100 && !stop_; ++i) Sleep(20);
        }
    }
    CloseHandle(event);
    opus_decoder_destroy(decoder);
}

}  // namespace fd::audio
