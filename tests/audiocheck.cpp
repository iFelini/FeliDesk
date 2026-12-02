// Checks the audio of the Linux version against a PulseAudio server (the script test-linux.sh starts one
// with a virtual output): a tone played on the output is captured, sent as packets, and played again;
// silence is not sent. Needs a server with two virtual outputs (the script test-linux.sh starts one):
//   audiocheck SINK_A SINK_B       the tone is played on A and captured from it; the packets are played on B
// (on one output the player would be heard by the capture, and the test would never reach silence).
// Last, the mixer: two other programs (pacat) play two different tones, and what is sent follows the
// volume chosen for each one.
#include <opus.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <mutex>
#include <thread>
#include <vector>

#include "audio/apps.h"
#include "audio/audio.h"
#include "session/protocol.h"

using namespace fd;
using namespace std::chrono;

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("  FAILED: %s\n", what);
    }
}

// A tone of 440 Hz on the default output for `seconds`
void playTone(double seconds) {
    pa_sample_spec spec{PA_SAMPLE_FLOAT32LE, 48000, 2};
    int error = 0;
    pa_simple* s = pa_simple_new(nullptr, "felidesk-audiocheck", PA_STREAM_PLAYBACK, nullptr, "tone", &spec, nullptr, nullptr, &error);
    if (!s) {
        std::printf("  cannot play a tone: %s\n", pa_strerror(error));
        return;
    }
    const int frames = 4800;
    std::vector<float> block(static_cast<size_t>(frames) * 2);
    double phase = 0;
    for (int done = 0; done < static_cast<int>(seconds * 48000); done += frames) {
        for (int i = 0; i < frames; ++i) {
            const float v = static_cast<float>(0.4 * std::sin(phase));
            phase += 2 * 3.14159265358979 * 440 / 48000;
            block[static_cast<size_t>(i) * 2] = block[static_cast<size_t>(i) * 2 + 1] = v;
        }
        pa_simple_write(s, block.data(), block.size() * sizeof(float), &error);
    }
    pa_simple_drain(s, &error);
    pa_simple_free(s);
}

// Another program playing a tone: pacat under a name of its own
pid_t playOther(const std::string& file, const std::string& program, const std::string& name, const std::string& sink) {
    setenv("PULSE_PROP", ("application.process.binary=" + program).c_str(), 1);
    std::vector<std::string> args = {"pacat", "--playback", "--format=float32le", "--rate=48000", "--channels=2",
                                     "--client-name=" + name, "--device=" + sink, file};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, "pacat", nullptr, nullptr, argv.data(), environ) != 0) pid = 0;
    unsetenv("PULSE_PROP");
    return pid;
}

void writeTone(const std::string& file, double hz, int seconds) {
    std::ofstream out(file, std::ios::binary);
    double phase = 0;
    for (int i = 0; i < seconds * 48000; ++i) {
        const float v = static_cast<float>(0.3 * std::sin(phase));
        phase += 2 * 3.14159265358979 * hz / 48000;
        const float both[2] = {v, v};
        out.write(reinterpret_cast<const char*>(both), sizeof both);
    }
}

// How strong a frequency is in what the packets carry (the amplitude of a sine at that pitch)
double strength(const std::vector<float>& left, double hz) {
    if (left.size() < 4800) return 0;
    double re = 0, im = 0;
    for (size_t i = 0; i < left.size(); ++i) {
        const double a = 2 * 3.14159265358979 * hz * static_cast<double>(i) / 48000;
        re += left[i] * std::cos(a);
        im += left[i] * std::sin(a);
    }
    return 2 * std::sqrt(re * re + im * im) / static_cast<double>(left.size());
}

std::vector<float> decode(const std::vector<Bytes>& packets) {
    int error = 0;
    OpusDecoder* decoder = opus_decoder_create(48000, 2, &error);
    std::vector<float> left;
    float pcm[480 * 2 * 4];
    for (const Bytes& p : packets) {
        if (p.size() <= sizeof(AudioPacketHeader)) continue;
        const int n = opus_decode_float(decoder, p.data() + sizeof(AudioPacketHeader),
                                        static_cast<int>(p.size() - sizeof(AudioPacketHeader)), pcm, 480 * 4, 0);
        for (int i = 0; i < n; ++i) left.push_back(pcm[i * 2]);
    }
    opus_decoder_destroy(decoder);
    return left;
}

void testMixer(const std::string& sink) {
    check(audio::appCaptureSupported(), "single applications can be captured");
    writeTone("/tmp/felidesk-tone-a.raw", 440, 40);
    writeTone("/tmp/felidesk-tone-b.raw", 1000, 40);
    std::system(("pactl set-default-sink " + sink).c_str());
    const pid_t a = playOther("/tmp/felidesk-tone-a.raw", "tonea", "ToneA", sink);
    const pid_t b = playOther("/tmp/felidesk-tone-b.raw", "toneb", "ToneB", sink);
    std::this_thread::sleep_for(milliseconds(1500));
    std::map<std::string, std::string> apps;
    for (const auto& app : audio::listApps()) {
        std::printf("  application: %s (%s)%s\n", app.id.c_str(), app.name.c_str(), app.active ? ", playing" : "");
        apps[app.id] = app.name;
    }
    check(apps["tonea"] == "ToneA" && apps["toneb"] == "ToneB", "the programs that play are listed with their names");
    std::mutex mutex;
    std::vector<Bytes> sent;
    {
        audio::AudioSender sender([&](const Bytes& packet) {
            std::lock_guard lock(mutex);
            sent.push_back(packet);
        });
        auto listen = [&](std::map<std::string, float> gains) {
            sender.setMix(std::move(gains));
            std::this_thread::sleep_for(milliseconds(1500));  // the capture changes over
            {
                std::lock_guard lock(mutex);
                sent.clear();
            }
            std::this_thread::sleep_for(milliseconds(1000));
            std::lock_guard lock(mutex);
            return decode(sent);
        };
        auto report = [](const char* what, const std::vector<float>& left, double& low, double& high) {
            low = strength(left, 440);
            high = strength(left, 1000);
            std::printf("  %-28s 440 Hz %.3f, 1000 Hz %.3f (%zu samples)\n", what, low, high, left.size());
        };
        double low = 0, high = 0;
        report("everything:", listen({}), low, high);
        check(low > 0.15 && high > 0.15, "without a mix both programs are heard");
        report("the second one muted:", listen({{"toneb", 0.0f}}), low, high);
        check(low > 0.15 && high < 0.02, "a muted program is not sent, the other one stays");
        report("the first at half:", listen({{"tonea", 0.5f}}), low, high);
        check(high > 0.15 && low > high * 0.3 && low < high * 0.75, "a program turned down is sent quieter");
        report("back to everything:", listen({}), low, high);
        check(low > 0.15 && high > 0.15, "and without a mix again all is heard");
    }
    for (pid_t pid : {a, b})
        if (pid > 0) {
            kill(pid, SIGTERM);
            waitpid(pid, nullptr, 0);
        }
}
}  // namespace

// What arrives on an output: the strength of the two test tones, recorded from its monitor
int measure(const std::string& source) {
    pa_sample_spec spec{PA_SAMPLE_FLOAT32LE, 48000, 2};
    int error = 0;
    pa_simple* s = pa_simple_new(nullptr, "felidesk-measure", PA_STREAM_RECORD, source.c_str(), "measure", &spec, nullptr, nullptr, &error);
    if (!s) {
        std::printf("cannot record: %s\n", pa_strerror(error));
        return 1;
    }
    std::vector<float> block(4800 * 2), left;
    for (int i = 0; i < 15; ++i) {
        if (pa_simple_read(s, block.data(), block.size() * sizeof(float), &error) < 0) break;
        if (i >= 5)  // the first half second may hold what was there before
            for (size_t k = 0; k < block.size(); k += 2) left.push_back(block[k]);
    }
    pa_simple_free(s);
    std::printf("%d %d\n", static_cast<int>(strength(left, 440) * 1000), static_cast<int>(strength(left, 1000) * 1000));
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--tone") {
        writeTone(argv[2], std::atof(argv[3]), 60);
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--measure") return measure(argv[2]);
    if (argc < 3) {
        std::puts("uso: audiocheck SINK_A SINK_B");
        return 2;
    }
    const std::string sinkA = argv[1], sinkB = argv[2];
    std::atomic<int> packets{0};
    std::vector<Bytes> sent;
    std::mutex mutex;
    // the capture takes the monitor of the default output: A while the tone plays
    std::system(("pactl set-default-sink " + sinkA).c_str());
    {
        audio::AudioSender sender([&](const Bytes& packet) {
            ++packets;
            std::lock_guard lock(mutex);
            if (sent.size() < 2000) sent.push_back(packet);
        });
        std::this_thread::sleep_for(milliseconds(500));
        const int quiet = packets;
        playTone(2.0);
        std::this_thread::sleep_for(milliseconds(300));
        std::printf("  packets sent while the tone played: %d\n", packets.load());
        check(packets - quiet > 100, "a tone on the output is captured and sent in packets");
        // after a second of silence nothing more is sent
        std::this_thread::sleep_for(seconds(3));
        const int before = packets;
        std::this_thread::sleep_for(seconds(1));
        std::printf("  packets sent during a second of silence: %d\n", packets.load() - before);
        check(packets - before < 5, "silence is not sent");
    }
    // the packets are played by the player on the other output
    std::system(("pactl set-default-sink " + sinkB).c_str());
    {
        audio::AudioPlayer player;
        std::this_thread::sleep_for(milliseconds(300));
        for (const Bytes& packet : sent) {
            player.push(packet.data(), packet.size());
            std::this_thread::sleep_for(milliseconds(10));
        }
        std::this_thread::sleep_for(milliseconds(300));
        std::printf("  packets played: %llu of %zu\n", static_cast<unsigned long long>(player.packetsPlayed()), sent.size());
        check(player.packetsPlayed() > 100, "the packets are played on the other side");
    }
    testMixer(sinkA);
    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
