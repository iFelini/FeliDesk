#include "files/share.h"

#include <knownfolders.h>

#include <cwctype>

namespace fd::files {
namespace {

// The path Windows actually reaches, with every link and junction resolved.
std::wstring finalPath(HANDLE handle) {
    std::wstring path(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()),
                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= path.size()) return {};
    path.resize(n);
    while (!path.empty() && path.back() == L'\\') path.pop_back();
    return path;
}

std::wstring finalPath(const fs::path& p) {
    if (p.empty()) return {};
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring out = finalPath(h);
    CloseHandle(h);
    return out;
}

// Both already resolved: `child` is `parent` or something below it.
bool within(const std::wstring& child, const std::wstring& parent) {
    if (child.empty() || parent.empty() || child.size() < parent.size()) return false;
    if (CompareStringOrdinal(child.c_str(), static_cast<int>(parent.size()), parent.c_str(),
                             static_cast<int>(parent.size()), TRUE) != CSTR_EQUAL)
        return false;
    return child.size() == parent.size() || child[parent.size()] == L'\\';
}

}  // namespace

bool isLink(const fs::path& path) {
    WIN32_FIND_DATAW found{};
    HANDLE h = FindFirstFileW(path.c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(found.dwReserved0);
}

bool isPicture(const fs::path& file) {
    const std::wstring ext = file.extension().native();
    for (const wchar_t* known : {L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".webp"})
        if (_wcsicmp(ext.c_str(), known) == 0) return true;
    return false;
}

bool pictureContent(const fs::path& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char head[12] = {};
    DWORD n = 0;
    const bool read = ReadFile(h, head, sizeof head, &n, nullptr) != 0;
    CloseHandle(h);
    if (!read) return false;
    const std::string_view start(head, n);
    using namespace std::string_view_literals;
    return start.starts_with("\x89PNG\r\n\x1a\n"sv) || start.starts_with("\xff\xd8\xff"sv) ||
           start.starts_with("GIF87a"sv) || start.starts_with("GIF89a"sv) || start.starts_with("BM"sv) ||
           (n == 12 && start.starts_with("RIFF"sv) && start.substr(8) == "WEBP"sv);
}

bool shareableFolder(const fs::path& folder, const fs::path& ownData) {
    const std::wstring& raw = folder.native();
    // drive letters only: a network path would make this computer sign in elsewhere
    if (raw.size() < 3 || !std::iswalpha(raw[0]) || raw[1] != L':') return false;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return false;
    const std::wstring target = finalPath(folder);
    // "\\?\C:" is a whole drive
    if (target.size() <= 6 || target.rfind(L"\\\\?\\UNC\\", 0) == 0) return false;
    wchar_t temporary[MAX_PATH + 1] = L"";
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring temp = finalPath(fs::path(temporary));
    const fs::path sensitive[] = {knownFolder(FOLDERID_Windows),        knownFolder(FOLDERID_ProgramFiles),
                                  knownFolder(FOLDERID_ProgramFilesX86), knownFolder(FOLDERID_ProgramData),
                                  knownFolder(FOLDERID_RoamingAppData),  knownFolder(FOLDERID_LocalAppData),
                                  ownData};
    for (const fs::path& p : sensitive) {
        const std::wstring s = finalPath(p);
        if (s.empty()) continue;
        if (within(s, target)) return false;  // the folder would contain it
        if (within(target, s) && !(within(target, temp) && p != ownData)) return false;
    }
    return true;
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

bool handleInside(HANDLE handle, const fs::path& folder) { return within(finalPath(handle), finalPath(folder)); }

bool pathInside(const fs::path& existing, const fs::path& folder) {
    return within(finalPath(existing), finalPath(folder));
}

}  // namespace fd::files
