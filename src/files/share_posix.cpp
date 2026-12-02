// Linux side of files/share.h: what "inside the shared folder" means once symbolic links are resolved.
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include <cstdio>

#include "files/share.h"

namespace fd::files {
namespace {

// The path that is really reached, with every symbolic link resolved; empty if it does not exist.
std::string finalPath(const fs::path& p) {
    if (p.empty()) return {};
    char buf[PATH_MAX];
    if (!::realpath(p.c_str(), buf)) return {};
    return buf;
}

std::string finalPath(NativeHandle handle) {
    if (handle < 0) return {};
    char link[64], buf[PATH_MAX];
    std::snprintf(link, sizeof link, "/proc/self/fd/%d", handle);
    const ssize_t n = ::readlink(link, buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

// Both already resolved: `child` is `parent` or something below it.
bool within(const std::string& child, const std::string& parent) {
    if (child.empty() || parent.empty() || child.size() < parent.size()) return false;
    if (child.compare(0, parent.size(), parent) != 0) return false;
    return child.size() == parent.size() || parent == "/" || child[parent.size()] == '/';
}

}  // namespace

bool shareableFolder(const fs::path& folder, const fs::path& ownData) {
    const std::string& raw = folder.native();
    if (raw.empty() || raw[0] != '/') return false;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return false;
    const std::string target = finalPath(folder);
    if (target.empty() || target == "/") return false;  // the whole computer
    const std::string temp = finalPath(fs::temp_directory_path(ec));
    const fs::path home = homeDir();
    const fs::path sensitive[] = {"/etc",  "/usr",  "/bin",  "/sbin", "/lib",  "/lib32",          "/lib64",
                                  "/boot", "/dev",  "/proc", "/sys",  "/run",  "/var",            "/root",
                                  home / ".ssh", home / ".gnupg", home / ".password-store",
                                  xdgDir("XDG_CONFIG_HOME", ".config"), xdgDir("XDG_DATA_HOME", ".local/share"),
                                  xdgDir("XDG_CACHE_HOME", ".cache"), home / ".mozilla", ownData};
    for (const fs::path& p : sensitive) {
        const std::string s = finalPath(p);
        if (s.empty()) continue;
        if (within(s, target)) return false;  // the folder would contain it
        if (within(target, s) && !(within(target, temp) && p != ownData)) return false;
    }
    return true;
}

bool handleInside(NativeHandle handle, const fs::path& folder) { return within(finalPath(handle), finalPath(folder)); }

bool pathInside(const fs::path& existing, const fs::path& folder) {
    return within(finalPath(existing), finalPath(folder));
}

}  // namespace fd::files
