// The applications that play sound on Linux, and the capture of each one on its own, through the
// PulseAudio interface (which PipeWire also speaks): every stream a program plays is a "sink input",
// and its sound can be recorded from the monitor of its output, restricted to that stream. Applications
// are told apart by the name of their program; the numbers in AppInfo::processes are those of the
// streams. What is heard at this computer never changes.
#include <pulse/pulseaudio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "audio/apps.h"

namespace fd::audio {
namespace {

constexpr size_t kChunkBytes = 480 * 2 * sizeof(float);  // 10 ms of stereo at 48 kHz

// A connection to the sound server of its own, driven by the thread that uses it; every wait is bounded
struct Connection {
    pa_mainloop* loop = nullptr;
    pa_context* context = nullptr;

    ~Connection() {
        if (context) {
            pa_context_disconnect(context);
            pa_context_unref(context);
        }
        if (loop) pa_mainloop_free(loop);
    }

    bool run(int ms) {
        if (pa_mainloop_prepare(loop, static_cast<pa_usec_t>(ms) * 1000) < 0) return false;
        if (pa_mainloop_poll(loop) < 0 && errno != EINTR) return false;
        return pa_mainloop_dispatch(loop) >= 0;
    }

    template <class F>
    bool waitFor(F&& done, int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!done()) {
            if (std::chrono::steady_clock::now() >= end || !run(20)) return false;
            const auto state = pa_context_get_state(context);
            if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) return false;
        }
        return true;
    }

    bool open() {
        loop = pa_mainloop_new();
        if (!loop) return false;
        context = pa_context_new(pa_mainloop_get_api(loop), "FeliDesk");
        if (!context || pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0) return false;
        return waitFor([this] { return pa_context_get_state(context) == PA_CONTEXT_READY; }, 2000);
    }

    bool finish(pa_operation* op) {
        if (!op) return false;
        const bool done = waitFor([op] { return pa_operation_get_state(op) != PA_OPERATION_RUNNING; }, 2000);
        if (!done) pa_operation_cancel(op);
        pa_operation_unref(op);
        return done;
    }
};

std::string property(pa_proplist* list, const char* key) {
    const char* v = pa_proplist_gets(list, key);
    return v ? v : "";
}

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

}  // namespace

std::vector<AppInfo> listApps(bool) {
    Connection pulse;
    if (!pulse.open()) return {};
    std::vector<AppInfo> out;
    pa_operation* op = pa_context_get_sink_input_info_list(
        pulse.context,
        [](pa_context*, const pa_sink_input_info* info, int end, void* data) {
            if (end || !info) return;
            auto& apps = *static_cast<std::vector<AppInfo>*>(data);
            std::string program = property(info->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
            const std::string name = property(info->proplist, PA_PROP_APPLICATION_NAME);
            if (program.empty()) program = name;
            if (program.empty()) return;  // a stream of the server itself (a loopback, a filter)
            const std::string pid = property(info->proplist, PA_PROP_APPLICATION_PROCESS_ID);
            if (!pid.empty() && std::strtol(pid.c_str(), nullptr, 10) == static_cast<long>(::getpid())) return;
            const std::string id = lower(program).substr(0, 200);
            auto it = std::find_if(apps.begin(), apps.end(), [&](const AppInfo& a) { return a.id == id; });
            if (it == apps.end()) {
                AppInfo app;
                app.id = id;
                app.name = (name.empty() ? program : name).substr(0, 60);
                apps.push_back(std::move(app));
                it = apps.end() - 1;
            }
            it->active = it->active || !info->corked;
            it->processes.push_back(info->index);
        },
        &out);
    if (!pulse.finish(op)) return {};
    std::sort(out.begin(), out.end(), [](const AppInfo& a, const AppInfo& b) { return lower(a.name) < lower(b.name); });
    return out;
}

// Asked often (every time the choices change, every second while they are on screen): a server that
// answered once is believed, one that did not is asked again after a while
bool appCaptureSupported() {
    static std::atomic<bool> found{false};
    static std::atomic<uint64_t> asked{0};
    if (found) return true;
    const uint64_t now = steadyMs();
    if (asked && now - asked < 10000) return false;
    asked = now;
    Connection pulse;
    if (pulse.open()) found = true;
    return found;
}

struct AppCapture::Impl {
    Connection pulse;
    pa_stream* stream = nullptr;
    ~Impl() {
        if (stream) {
            pa_stream_disconnect(stream);
            pa_stream_unref(stream);
        }
    }
};

AppCapture::AppCapture(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AppCapture::~AppCapture() = default;

std::unique_ptr<AppCapture> AppCapture::open(uint32_t index) {
    auto impl = std::make_unique<Impl>();
    Connection& pulse = impl->pulse;
    if (!pulse.open()) return nullptr;
    // the output the stream plays on, and that output's monitor
    struct Found {
        uint32_t sink = PA_INVALID_INDEX;
        std::string monitor;
    } found;
    if (!pulse.finish(pa_context_get_sink_input_info(
            pulse.context, index,
            [](pa_context*, const pa_sink_input_info* info, int end, void* data) {
                if (!end && info) static_cast<Found*>(data)->sink = info->sink;
            },
            &found)) ||
        found.sink == PA_INVALID_INDEX)
        return nullptr;
    if (!pulse.finish(pa_context_get_sink_info_by_index(
            pulse.context, found.sink,
            [](pa_context*, const pa_sink_info* info, int end, void* data) {
                if (!end && info && info->monitor_source_name) static_cast<Found*>(data)->monitor = info->monitor_source_name;
            },
            &found)) ||
        found.monitor.empty())
        return nullptr;
    pa_sample_spec spec{};
    spec.format = PA_SAMPLE_FLOAT32LE;
    spec.rate = 48000;
    spec.channels = 2;
    impl->stream = pa_stream_new(pulse.context, "remote audio of one application", &spec, nullptr);
    if (!impl->stream || pa_stream_set_monitor_stream(impl->stream, index) < 0) return nullptr;
    pa_buffer_attr attr{};
    attr.maxlength = static_cast<uint32_t>(-1);
    attr.tlength = attr.prebuf = attr.minreq = static_cast<uint32_t>(-1);
    attr.fragsize = static_cast<uint32_t>(kChunkBytes);
    if (pa_stream_connect_record(impl->stream, found.monitor.c_str(), &attr,
                                 static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE)) < 0)
        return nullptr;
    pa_stream* stream = impl->stream;
    pulse.waitFor([stream] { return pa_stream_get_state(stream) != PA_STREAM_CREATING; }, 1500);
    if (pa_stream_get_state(stream) != PA_STREAM_READY) return nullptr;
    return std::unique_ptr<AppCapture>(new AppCapture(std::move(impl)));
}

bool AppCapture::read(std::deque<float>& out) {
    Connection& pulse = impl_->pulse;
    // what has arrived, without waiting for more
    while (pa_mainloop_iterate(pulse.loop, 0, nullptr) > 0) {
    }
    if (pa_context_get_state(pulse.context) != PA_CONTEXT_READY || pa_stream_get_state(impl_->stream) != PA_STREAM_READY)
        return false;
    const void* data = nullptr;
    size_t bytes = 0;
    while (pa_stream_readable_size(impl_->stream) > 0 && pa_stream_peek(impl_->stream, &data, &bytes) >= 0 && bytes > 0) {
        if (data) {
            const size_t samples = bytes / sizeof(float);
            const size_t at = out.size();
            out.resize(at + samples);
            const auto* bytesIn = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < samples; ++i) std::memcpy(&out[at + i], bytesIn + i * sizeof(float), sizeof(float));
        }
        pa_stream_drop(impl_->stream);
    }
    return true;
}

}  // namespace fd::audio
