#include "files/share.h"

#include <cwctype>

namespace fd::files {

bool isLink(const fs::path& path) { return entryKind(path) == EntryKind::Link; }

bool isPicture(const fs::path& file) {
    const std::wstring ext = file.extension().wstring();
    for (const wchar_t* known : {L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".webp"})
        if (compareNames(ext, known) == 0) return true;
    return false;
}

bool pictureContent(const fs::path& file) {
    File f = File::openRead(file);
    if (!f.valid()) return false;
    char head[12] = {};
    const size_t n = f.read(head, sizeof head);
    if (n == 0) return false;
    const std::string_view start(head, n);
    using namespace std::string_view_literals;
    return start.starts_with("\x89PNG\r\n\x1a\n"sv) || start.starts_with("\xff\xd8\xff"sv) ||
           start.starts_with("GIF87a"sv) || start.starts_with("GIF89a"sv) || start.starts_with("BM"sv) ||
           (n == 12 && start.starts_with("RIFF"sv) && start.substr(8) == "WEBP"sv);
}

std::optional<fs::path> resolveShared(const fs::path& folder, std::string_view sharedPath) {
    if (folder.empty() || !isSharedPath(sharedPath)) return std::nullopt;
    std::string_view relative = sharedPath.substr(kShareScheme.size());
    fs::path out = folder;
    if (!relative.empty()) {
        // rejects "..", drive letters, streams and reserved names
        const auto joined = safeJoin(folder, relative);
        if (!joined) return std::nullopt;
        out = *joined;
    }
    if (!pathInside(out, folder)) return std::nullopt;
    return out;
}

}  // namespace fd::files
