// The order of two versions ("x.y.z"): shared by the updater of Windows and the news of the window on Linux.
#include <optional>
#include <string>
#include <vector>

#include "update/updater.h"

namespace fd::update {

std::optional<int> compareVersions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v) -> std::optional<std::vector<unsigned long>> {
        std::vector<unsigned long> out{0};
        bool digits = false;
        for (char c : v) {
            if (c >= '0' && c <= '9' && out.back() < 100000) {
                out.back() = out.back() * 10 + static_cast<unsigned long>(c - '0');
                digits = true;
            } else if (c == '.' && digits && out.size() < 4) {
                out.push_back(0);
                digits = false;
            } else {
                return std::nullopt;
            }
        }
        if (!digits) return std::nullopt;
        out.resize(4, 0);
        return out;
    };
    const auto x = parts(a), y = parts(b);
    if (!x || !y) return std::nullopt;
    return *x < *y ? -1 : *x > *y ? 1 : 0;
}

}  // namespace fd::update
