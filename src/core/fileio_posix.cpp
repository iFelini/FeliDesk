// Linux side of core/fileio.h.
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cwctype>
#include <fstream>

#include "core/fileio.h"

namespace fd {

File File::openRead(const fs::path& path) {
    File f;
    f.handle_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f.handle_ >= 0) ::posix_fadvise(f.handle_, 0, 0, POSIX_FADV_SEQUENTIAL);
    return f;
}

File File::create(const fs::path& path) {
    File f;
    // O_NOFOLLOW: a link placed where the file goes must not lead the data somewhere else
    f.handle_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0666);
    return f;
}

size_t File::read(void* out, size_t size) {
    auto* p = static_cast<uint8_t*>(out);
    size_t got = 0;
    while (got < size) {
        const ssize_t n = ::read(handle_, p + got, size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    return got;
}

bool File::write(const void* data, size_t size) {
    auto* p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < size) {
        const ssize_t n = ::write(handle_, p + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}

void File::close() {
    if (handle_ != kNoHandle) ::close(handle_);
    handle_ = kNoHandle;
}

bool removeFile(const fs::path& path) { return ::unlink(path.c_str()) == 0; }

bool moveFile(const fs::path& from, const fs::path& to) {
    // never replaces an existing file, and without a gap between the check and the move
    if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) return true;
    if (errno != ENOSYS && errno != EINVAL) return false;
    struct stat st{};
    if (::lstat(to.c_str(), &st) == 0) return false;  // an old kernel or file system: the check alone
    return ::rename(from.c_str(), to.c_str()) == 0;
}

EntryKind entryKind(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return EntryKind::Missing;
    if (S_ISLNK(st.st_mode)) return EntryKind::Link;
    return S_ISDIR(st.st_mode) ? EntryKind::Folder : EntryKind::File;
}

bool listFolder(const fs::path& folder, bool skipLinks, size_t limit, std::vector<DirEntry>& out) {
    DIR* dir = ::opendir(folder.c_str());
    if (!dir) return false;
    while (const dirent* e = ::readdir(dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        struct stat st{};
        if (::fstatat(::dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISLNK(st.st_mode)) {
            if (skipLinks) continue;
            // a link is shown as what it leads to, if that exists
            if (::fstatat(::dirfd(dir), e->d_name, &st, 0) != 0) continue;
        }
        out.push_back({widen(name), S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0u : static_cast<uint64_t>(st.st_size)});
        if (out.size() >= limit) break;
    }
    ::closedir(dir);
    return true;
}

int compareNames(const std::wstring& a, const std::wstring& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const wint_t x = std::towlower(static_cast<wint_t>(a[i])), y = std::towlower(static_cast<wint_t>(b[i]));
        if (x != y) return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1);
}

namespace {
// The user's folders as the desktop sets them in ~/.config/user-dirs.dirs, else the usual names.
fs::path userDir(const char* key, const char* fallback) {
    std::ifstream in(xdgDir("XDG_CONFIG_HOME", ".config") / "user-dirs.dirs");
    std::string line;
    const std::string prefix = std::string("XDG_") + key + "_DIR=";
    while (std::getline(in, line)) {
        if (line.rfind(prefix, 0) != 0) continue;
        std::string v = line.substr(prefix.size());
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME/", 0) == 0) return homeDir() / v.substr(6);
        if (!v.empty() && v[0] == '/') return fs::path(v);
    }
    return homeDir() / fallback;
}
}  // namespace

std::vector<std::pair<std::string, fs::path>> startFolders() {
    std::vector<std::pair<std::string, fs::path>> out;
    std::error_code ec;
    out.emplace_back("Home", homeDir());
    for (const auto& [key, fallback] : {std::pair{"DESKTOP", "Desktop"}, {"DOCUMENTS", "Documents"},
                                         {"DOWNLOAD", "Downloads"}, {"PICTURES", "Pictures"}}) {
        const fs::path p = userDir(key, fallback);
        if (fs::is_directory(p, ec) && p != homeDir()) out.emplace_back(pathUtf8(p.filename()), p);
    }
    out.emplace_back("Computer (/)", fs::path("/"));
    return out;
}

fs::path picturesFolder() { return userDir("PICTURES", "Pictures"); }

fs::path userFolder(UserFolder which) {
    return which == UserFolder::Downloads ? userDir("DOWNLOAD", "Downloads") : userDir("DOCUMENTS", "Documents");
}

// Remote requests may only name absolute paths of real files: not the system's views of
// processes, devices and kernel (a stream there never ends).
bool onLocalDisk(const fs::path& p) {
    const std::string& s = p.native();
    if (s.empty() || s[0] != '/') return false;
    for (const char* special : {"/proc", "/sys", "/dev"}) {
        const size_t n = std::char_traits<char>::length(special);
        if (s.compare(0, n, special) == 0 && (s.size() == n || s[n] == '/')) return false;
    }
    return true;
}

}  // namespace fd
