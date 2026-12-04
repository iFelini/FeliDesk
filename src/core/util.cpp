#include "core/util.h"

#ifdef _WIN32
#include <knownfolders.h>
#include <shlobj.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>

namespace fd {

#ifdef _WIN32

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string pathUtf8(const fs::path& p) { return narrow(p.native()); }
fs::path utf8Path(std::string_view s) { return fs::path(widen(s)); }

std::string base64Encode(const void* data, size_t size) {
    if (size == 0) return {};
    DWORD n = 0;
    const DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, nullptr, &n);
    std::string out(n, '\0');
    CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, out.data(), &n);
    out.resize(n);
    return out;
}

std::optional<Bytes> base64Decode(std::string_view text) {
    if (text.empty()) return Bytes{};
    DWORD n = 0;
    if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), CRYPT_STRING_BASE64, nullptr, &n,
                              nullptr, nullptr))
        return std::nullopt;
    Bytes out(n);
    if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), CRYPT_STRING_BASE64, out.data(), &n,
                              nullptr, nullptr))
        return std::nullopt;
    out.resize(n);
    return out;
}

#else  // ---- Linux and other POSIX systems: wchar_t holds one Unicode code point ----

std::wstring widen(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const auto b = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0xFFFD;
        size_t len = 1;
        if (b < 0x80) {
            cp = b;
        } else if (b >= 0xC2 && b <= 0xF4) {
            const size_t need = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1;
            uint32_t v = b & (0x3F >> need);
            bool good = i + need < s.size();  // the continuation bytes must all be there
            for (size_t k = 1; good && k <= need; ++k) {
                const auto c = static_cast<unsigned char>(s[i + k]);
                if ((c & 0xC0) != 0x80) good = false;
                v = (v << 6) | (c & 0x3F);
            }
            // reject overlong forms, surrogates and values beyond Unicode
            const uint32_t least = need == 1 ? 0x80 : need == 2 ? 0x800 : 0x10000;
            if (good && v >= least && v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF)) {
                cp = v;
                len = need + 1;
            }
        }
        out.push_back(static_cast<wchar_t>(cp));
        i += len;
    }
    return out;
}

std::string narrow(std::wstring_view w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w) {
        uint32_t cp = static_cast<uint32_t>(c);
        if ((cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) cp = 0xFFFD;
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

// File names on Linux are bytes: they are kept as they are, whatever they hold.
std::string pathUtf8(const fs::path& p) { return p.string(); }
fs::path utf8Path(std::string_view s) { return fs::path(std::string(s)); }

namespace {
constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}

std::string base64Encode(const void* data, size_t size) {
    auto p = static_cast<const uint8_t*>(data);
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t v = (uint32_t(p[i]) << 16) | (i + 1 < size ? uint32_t(p[i + 1]) << 8 : 0) |
                           (i + 2 < size ? uint32_t(p[i + 2]) : 0);
        out.push_back(kB64[(v >> 18) & 63]);
        out.push_back(kB64[(v >> 12) & 63]);
        out.push_back(i + 1 < size ? kB64[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < size ? kB64[v & 63] : '=');
    }
    return out;
}

std::optional<Bytes> base64Decode(std::string_view text) {
    Bytes out;
    out.reserve(text.size() / 4 * 3);
    uint32_t acc = 0;
    int bits = 0, pad = 0, chars = 0;
    for (char ch : text) {
        if (ch == '\r' || ch == '\n' || ch == ' ' || ch == '\t') continue;
        if (ch == '=') {
            ++pad;
            continue;
        }
        if (pad) return std::nullopt;  // nothing may follow the padding
        const char* at = ch ? std::strchr(kB64, ch) : nullptr;
        if (!at) return std::nullopt;
        acc = (acc << 6) | static_cast<uint32_t>(at - kB64);
        bits += 6;
        ++chars;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }
    if (pad > 2 || (chars % 4 == 1) || (pad && (chars + pad) % 4 != 0)) return std::nullopt;
    return out;
}

#endif

std::string hexEncode(const void* data, size_t size) {
    static const char* d = "0123456789abcdef";
    auto p = static_cast<const uint8_t*>(data);
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(d[p[i] >> 4]);
        out.push_back(d[p[i] & 15]);
    }
    return out;
}

#ifdef _WIN32
uint64_t steadyUs() {
    static const LONGLONG freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(c.QuadPart / freq * 1000000 + (c.QuadPart % freq) * 1000000 / freq);
}
#else
uint64_t steadyUs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000ull + static_cast<uint64_t>(t.tv_nsec) / 1000;
}
#endif

uint64_t steadyMs() { return steadyUs() / 1000; }

int64_t unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

#ifdef _WIN32

std::optional<Bytes> readFile(const fs::path& path, size_t maxSize) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    LARGE_INTEGER size{};
    std::optional<Bytes> result;
    if (GetFileSizeEx(h, &size) && static_cast<uint64_t>(size.QuadPart) <= maxSize) {
        Bytes b(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        if (b.empty() || (ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &read, nullptr) && read == b.size()))
            result = std::move(b);
    }
    CloseHandle(h);
    return result;
}

bool writeFileAtomic(const fs::path& path, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path tmp = path;
    tmp += L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = size == 0 || (WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) && written == size);
    ok = FlushFileBuffers(h) && ok;
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

fs::path knownFolder(const GUID& id) {
    PWSTR raw = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw))) out = raw;
    CoTaskMemFree(raw);
    return out;
}

fs::path exePath() {
    std::wstring buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return fs::path(buf);
}

std::string computerName() {
    wchar_t buf[256];
    DWORD n = 256;
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &n)) return "PC";
    return narrow(std::wstring_view(buf, n));
}

std::string hrText(HRESULT hr) {
    char code[16];
    std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
    char* msg = nullptr;
    DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                             reinterpret_cast<char*>(&msg), 0, nullptr);
    std::string out = code;
    if (n) {
        std::string m(msg, n);
        while (!m.empty() && (m.back() == '\r' || m.back() == '\n' || m.back() == ' ')) m.pop_back();
        out += " (" + m + ")";
    }
    if (msg) LocalFree(msg);
    return out;
}

#else

std::optional<Bytes> readFile(const fs::path& path, size_t maxSize) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    struct stat st{};
    std::optional<Bytes> result;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && static_cast<uint64_t>(st.st_size) <= maxSize) {
        Bytes b(static_cast<size_t>(st.st_size));
        size_t got = 0;
        while (got < b.size()) {
            const ssize_t n = ::read(fd, b.data() + got, b.size() - got);
            if (n <= 0) break;
            got += static_cast<size_t>(n);
        }
        if (got == b.size()) result = std::move(b);
    }
    ::close(fd);
    return result;
}

bool writeFileAtomic(const fs::path& path, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path tmp = path;
    tmp += ".tmp";
    // 0600: what is stored here (keys, settings) is for the owner only
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = true;
    auto p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (ok && done < size) {
        const ssize_t n = ::write(fd, p + done, size - done);
        if (n <= 0) ok = false;
        else done += static_cast<size_t>(n);
    }
    ok = ::fsync(fd) == 0 && ok;
    ok = ::close(fd) == 0 && ok;
    if (ok) ok = ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) ::unlink(tmp.c_str());
    return ok;
}

fs::path homeDir() {
    if (const char* h = std::getenv("HOME"); h && *h) return fs::path(h);
    return fs::path("/tmp");
}

fs::path xdgDir(const char* variable, const char* fallbackBelowHome) {
    if (const char* v = std::getenv(variable); v && v[0] == '/') return fs::path(v);
    return homeDir() / fallbackBelowHome;
}

fs::path exePath() {
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    return n > 0 ? fs::path(std::string(buf, static_cast<size_t>(n))) : fs::path();
}

std::string computerName() {
    char buf[256]{};
    if (::gethostname(buf, sizeof buf - 1) != 0 || !buf[0]) return "PC";
    return buf;
}

#endif

namespace {
// Characters that are not seen but change what is read: line breaks and other controls, and
// those that turn the writing direction around ("photo<mark>gnp.exe" reads "photoexe.png").
bool isDeceptive(wchar_t c) {
    return c < 32 || (c >= 0x7F && c <= 0x9F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}
// Marks with no shape of their own: harmless in a file name, of no use in a person's name.
bool isInvisible(wchar_t c) {
    return c == 0x061C || c == 0x200B || c == 0x200E || c == 0x200F || c == 0x2060 || c == 0xFEFF;
}
}  // namespace

std::string cleanName(std::string_view text, size_t maxChars) {
    std::wstring out;
    for (wchar_t c : widen(text.substr(0, maxChars * 4))) {
        if (c == L'\t' || c == L'\n' || c == L'\r')
            out += L' ';
        else if (!isDeceptive(c) && !isInvisible(c))
            out += c;
        if (out.size() >= maxChars) break;
    }
    // never half of a surrogate pair at the end
    if (!out.empty() && out.back() >= 0xD800 && out.back() <= 0xDBFF) out.pop_back();
    while (!out.empty() && out.back() == L' ') out.pop_back();
    out.erase(0, out.find_first_not_of(L' ') == std::wstring::npos ? out.size() : out.find_first_not_of(L' '));
    return narrow(out);
}

static bool isReservedName(std::wstring name) {
    if (auto dot = name.find(L'.'); dot != std::wstring::npos) name.resize(dot);
    while (!name.empty() && name.back() == L' ') name.pop_back();
    for (auto& c : name) c = static_cast<wchar_t>(std::towupper(c));
    if (name == L"CON" || name == L"PRN" || name == L"AUX" || name == L"NUL" || name == L"CONIN$" || name == L"CONOUT$")
        return true;
    return name.size() == 4 && (name.starts_with(L"COM") || name.starts_with(L"LPT")) &&
           ((name[3] >= L'0' && name[3] <= L'9') || name[3] == L'\x00B9' || name[3] == L'\x00B2' || name[3] == L'\x00B3');
}

std::optional<fs::path> safeJoin(const fs::path& base, std::string_view relative) {
    if (relative.empty() || relative.size() > 2000) return std::nullopt;
    std::wstring rel = widen(relative);
    if (rel.empty()) return std::nullopt;
    fs::path out = base;
    size_t start = 0;
    int parts = 0;
    while (start <= rel.size()) {
        size_t end = rel.find_first_of(L"/\\", start);
        if (end == std::wstring::npos) end = rel.size();
        std::wstring part = rel.substr(start, end - start);
        start = end + 1;
        if (part.empty() || part == L"." || part == L"..") return std::nullopt;
        if (part.size() > 255 || part.back() == L'.' || part.back() == L' ') return std::nullopt;
        for (wchar_t c : part)
            if (isDeceptive(c) || wcschr(L"<>:\"|?*", c)) return std::nullopt;
        if (isReservedName(part)) return std::nullopt;
        out /= part;
        if (++parts > 64) return std::nullopt;
    }
    return out;
}

fs::path uniquePath(const fs::path& wanted) {
    std::error_code ec;
    if (!fs::exists(wanted, ec)) return wanted;
    fs::path stem = wanted.stem(), ext = wanted.extension();
    for (int i = 2; i < 10000; ++i) {
        fs::path candidate = wanted.parent_path() / (stem.native() + fs::path(L" (" + std::to_wstring(i) + L")").native() + ext.native());
        if (!fs::exists(candidate, ec)) return candidate;
    }
    return wanted.parent_path() / (stem.native() + fs::path(L" " + std::to_wstring(steadyUs())).native() + ext.native());
}

}  // namespace fd
