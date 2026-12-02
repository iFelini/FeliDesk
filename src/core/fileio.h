// What the file transfer code needs from the operating system, in one place for Windows and Linux:
// opening files, moving and removing them, looking into folders.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "core/util.h"

namespace fd {

#ifdef _WIN32
using NativeHandle = HANDLE;
inline const NativeHandle kNoHandle = INVALID_HANDLE_VALUE;
#else
using NativeHandle = int;
inline constexpr NativeHandle kNoHandle = -1;
#endif

// An open file. Reading and writing are in blocks; a short read means the end or an error.
class File {
public:
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&& other) noexcept : handle_(std::exchange(other.handle_, kNoHandle)) {}
    File& operator=(File&& other) noexcept {
        if (this != &other) {
            close();
            handle_ = std::exchange(other.handle_, kNoHandle);
        }
        return *this;
    }
    ~File() { close(); }

    // For sending: other programs may still read, rename or delete the file meanwhile.
    static File openRead(const fs::path& path);
    // For receiving: the file is created (or emptied) and only this program writes to it.
    static File create(const fs::path& path);

    bool valid() const { return handle_ != kNoHandle; }
    NativeHandle native() const { return handle_; }
    // Number of bytes read (0 at the end or on an error).
    size_t read(void* out, size_t size);
    bool write(const void* data, size_t size);
    void close();

private:
    NativeHandle handle_ = kNoHandle;
};

bool removeFile(const fs::path& path);
// Fails if `to` exists.
bool moveFile(const fs::path& from, const fs::path& to);

enum class EntryKind { Missing, File, Folder, Link };
// What `path` is, without following a link that ends in it. Windows: only junctions and symbolic
// links count as links, other reparse points (cloud folders) are ordinary files and folders.
EntryKind entryKind(const fs::path& path);

struct DirEntry {
    std::wstring name;
    bool folder = false;
    uint64_t size = 0;
};
// The entries of a folder (without "." and ".."), at most `limit`. Links are left out when
// `skipLinks`. False if the folder cannot be read.
bool listFolder(const fs::path& folder, bool skipLinks, size_t limit, std::vector<DirEntry>& out);

// Compares two names the way the system sorts them in a list: without regard to case.
int compareNames(const std::wstring& a, const std::wstring& b);

// Where the other side may start looking: the folders people usually share, and the drives
// (Windows) or the root (Linux). Each with the name to show.
std::vector<std::pair<std::string, fs::path>> startFolders();

// The folders of the user that FeliDesk puts things in or by default shares from.
enum class UserFolder { Downloads, Documents };
fs::path userFolder(UserFolder which);  // empty if the system does not say

// Whether a path is on a local disk and not on the network (the other side must not make this
// computer sign in somewhere else).
bool onLocalDisk(const fs::path& path);

}  // namespace fd
