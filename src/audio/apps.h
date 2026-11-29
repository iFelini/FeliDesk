// The applications that play sound on this computer, and the capture of each one on its own
// (WASAPI process loopback). Used to give the person watching a mix of their choice: what
// is heard at this computer never changes.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/util.h"

namespace fd::audio {

struct AppInfo {
    std::string id;    // file name of the program, lower case: "discord.exe"
    std::string name;  // what to show
    bool active = false;
    std::vector<uint32_t> processes;  // the top of each process tree to capture
};

struct ProcessEntry {
    uint32_t pid = 0;
    uint32_t parent = 0;
    std::string exe;       // lower case file name
    uint64_t started = 0;  // creation time, 0 if unknown
};

struct SessionEntry {
    uint32_t pid = 0;
    bool active = false;
};

// Puts the audio sessions of the same program together. A capture includes the processes a
// program started, so a program started by another one that plays sound shares its entry.
std::vector<AppInfo> groupApps(const std::vector<SessionEntry>& sessions,
                               const std::map<uint32_t, ProcessEntry>& processes, uint32_t self);

// Applications with an audio session on any output of this computer, sorted by name.
// Without `names` the entries keep the file names, which is quicker.
std::vector<AppInfo> listApps(bool names = true);

// False on Windows versions that cannot capture a single application.
bool appCaptureSupported();

// The sound of one process tree, 48 kHz stereo float.
class AppCapture {
public:
    static std::unique_ptr<AppCapture> open(uint32_t pid);
    ~AppCapture();
    // Appends what arrived since the last call; false once the capture stopped working.
    bool read(std::deque<float>& out);

private:
    struct Impl;
    explicit AppCapture(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// What one application contributes to the mix, with a short cushion against irregular delivery.
struct MixSource {
    std::deque<float> samples;
    bool started = false;
};

// Adds `frames` stereo frames of the source, scaled by `gain`, to `out`.
void mixInto(MixSource& source, float gain, float* out, size_t frames);

}  // namespace fd::audio
