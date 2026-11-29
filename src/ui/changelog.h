// What changed in each version, shown once after an update and on request.
#pragma once
#include <string>
#include <vector>

namespace fd::ui {

struct Change {
    const wchar_t* it;
    const wchar_t* en;
};

struct ReleaseNotes {
    const char* version;
    std::vector<Change> added, fixed, removed;
};

// Newest first. Every release adds its entry here (a test checks the current one is there).
const std::vector<ReleaseNotes>& changelog();

// The entries newer than `seen` up to `current`, newest first; all of them up to `current`
// when nothing is known about what was seen. Empty after going back to an older version.
std::vector<const ReleaseNotes*> notesSince(const std::string& seen, const std::string& current);

}  // namespace fd::ui
