// Windows side of core/fileio.h. It does what the transfer code used to do itself.
#include "core/fileio.h"

#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cwchar>

namespace fd {

File File::openRead(const fs::path& path) {
    File f;
    f.handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    return f;
}

File File::create(const fs::path& path) {
    File f;
    f.handle_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    return f;
}

size_t File::read(void* out, size_t size) {
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(size > 0x40000000 ? 0x40000000 : size);
    if (!ReadFile(handle_, out, want, &got, nullptr)) return 0;
    return got;
}

bool File::write(const void* data, size_t size) {
    DWORD done = 0;
    return WriteFile(handle_, data, static_cast<DWORD>(size), &done, nullptr) && done == size;
}

void File::close() {
    if (handle_ != kNoHandle) CloseHandle(handle_);
    handle_ = kNoHandle;
}

bool removeFile(const fs::path& path) { return DeleteFileW(path.c_str()) != 0; }
bool moveFile(const fs::path& from, const fs::path& to) { return MoveFileW(from.c_str(), to.c_str()) != 0; }

namespace {
// A junction or symbolic link, which may lead anywhere. Other reparse points, such as files
// of a synchronised cloud folder, are ordinary files.
bool isNameSurrogate(DWORD attributes, DWORD tag) {
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag);
}
}  // namespace

EntryKind entryKind(const fs::path& path) {
    WIN32_FIND_DATAW found{};
    HANDLE h = FindFirstFileW(path.c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) return EntryKind::Missing;
    FindClose(h);
    if (isNameSurrogate(found.dwFileAttributes, found.dwReserved0)) return EntryKind::Link;
    return (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? EntryKind::Folder : EntryKind::File;
}

bool listFolder(const fs::path& folder, bool skipLinks, size_t limit, std::vector<DirEntry>& out) {
    WIN32_FIND_DATAW found{};
    HANDLE h = FindFirstFileW((folder / L"*").c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        const std::wstring name = found.cFileName;
        if (name == L"." || name == L".." || (found.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM)) continue;
        if (skipLinks && isNameSurrogate(found.dwFileAttributes, found.dwReserved0)) continue;
        out.push_back({name, (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                       (static_cast<uint64_t>(found.nFileSizeHigh) << 32) | found.nFileSizeLow});
    } while (out.size() < limit && FindNextFileW(h, &found));
    FindClose(h);
    return true;
}

int compareNames(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()); }

std::vector<std::pair<std::string, fs::path>> startFolders() {
    std::vector<std::pair<std::string, fs::path>> out;
    for (const GUID* id : {&FOLDERID_Desktop, &FOLDERID_Documents, &FOLDERID_Downloads, &FOLDERID_Pictures}) {
        const fs::path p = knownFolder(*id);
        if (p.empty()) continue;
        // the name Explorer shows, e.g. "Documenti" for the Documents folder
        SHFILEINFOW info{};
        const bool named = SHGetFileInfoW(p.c_str(), 0, &info, sizeof info, SHGFI_DISPLAYNAME) != 0;
        out.emplace_back(named ? narrow(info.szDisplayName) : pathUtf8(p.filename()), p);
    }
    wchar_t drives[512];
    const DWORD n = GetLogicalDriveStringsW(511, drives);
    for (const wchar_t* d = drives; n && n < 511 && *d; d += wcslen(d) + 1) out.emplace_back(narrow(d), fs::path(d));
    return out;
}

fs::path userFolder(UserFolder which) {
    return knownFolder(which == UserFolder::Downloads ? FOLDERID_Downloads : FOLDERID_Documents);
}

// Remote requests may only name files on lettered drives. Network (UNC) and device paths
// are refused: opening them would let the other side make this PC authenticate elsewhere.
bool onLocalDisk(const fs::path& p) {
    const std::wstring& s = p.native();
    return s.size() >= 3 && iswalpha(s[0]) && s[1] == L':' && (s[2] == L'\\' || s[2] == L'/');
}

}  // namespace fd
