// Small cross-cutting helpers: text encoding, files, time, error handling.
#pragma once
#ifdef _WIN32
#include <windows.h>
#include <wrl/client.h>
#endif

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fd {

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#endif
using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view wide);
std::string pathUtf8(const fs::path& p);
fs::path utf8Path(std::string_view s);

std::string base64Encode(const void* data, size_t size);
inline std::string base64Encode(const Bytes& b) { return base64Encode(b.data(), b.size()); }
std::optional<Bytes> base64Decode(std::string_view text);
std::string hexEncode(const void* data, size_t size);

uint64_t steadyMs();
uint64_t steadyUs();
int64_t unixSeconds();

std::optional<Bytes> readFile(const fs::path& path, size_t maxSize = 16 * 1024 * 1024);
bool writeFileAtomic(const fs::path& path, const void* data, size_t size);

#ifdef _WIN32
fs::path knownFolder(const GUID& id);
#else
// The user's folders on Linux: the XDG variables when set, else the usual places below $HOME.
fs::path homeDir();
fs::path xdgDir(const char* variable, const char* fallbackBelowHome);
#endif
fs::path exePath();
std::string computerName();

#ifdef _WIN32
std::string hrText(HRESULT hr);
class HrError : public std::runtime_error {
public:
    HrError(const char* what, HRESULT hr) : std::runtime_error(std::string(what) + ": " + hrText(hr)), code(hr) {}
    HRESULT code;
};
inline void checkHr(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw HrError(what, hr);
}
#endif

// A name given by the other side, made fit to be shown: one line, nothing invisible or able
// to turn the writing around, at most `maxChars` characters.
std::string cleanName(std::string_view text, size_t maxChars);

// Joins an (untrusted) relative UTF-8 path below `base`. Returns nothing if the path
// is absolute, escapes the base folder, or uses names Windows treats specially.
std::optional<fs::path> safeJoin(const fs::path& base, std::string_view relative);
// Returns `wanted` or "name (2).ext" style variants until one does not exist.
fs::path uniquePath(const fs::path& wanted);
#ifndef _WIN32
fs::path picturesFolder();  // the user's folder for pictures, as the desktop sets it
#endif

}  // namespace fd

#include "core/compat.h"
