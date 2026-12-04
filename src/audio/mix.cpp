// Adding the sound of several applications into one, with a short cushion against irregular delivery:
// shared by Windows and Linux.
#include <algorithm>

#include "audio/apps.h"

namespace fd::audio {
namespace {
constexpr size_t kPrimeSamples = 48000 / 50 * 2;  // 20 ms before a source starts to be heard
constexpr size_t kMaxSamples = 48000 / 100 * 8 * 2;  // never more than 80 ms behind
}  // namespace

void mixInto(MixSource& source, float gain, float* out, size_t frames) {
    auto& s = source.samples;
    if (s.size() > kMaxSamples) s.erase(s.begin(), s.begin() + static_cast<long long>(s.size() - kPrimeSamples));
    if (!source.started && s.size() < std::max(kPrimeSamples, frames * 2)) return;
    source.started = true;
    const size_t n = std::min(s.size(), frames * 2);
    for (size_t i = 0; i < n; ++i) out[i] += s[i] * gain;
    s.erase(s.begin(), s.begin() + static_cast<long long>(n));
    if (n < frames * 2) source.started = false;  // ran dry: build the cushion again
}

}  // namespace fd::audio
