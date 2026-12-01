#include "core/util.h"

#include <knownfolders.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <chrono>
#include <cstdio>
#include <cwctype>

namespace fd {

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

uint64_t steadyMs() { return steadyUs() / 1000; }

int64_t unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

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
        fs::path candidate = wanted.parent_path() / (stem.native() + L" (" + std::to_wstring(i) + L")" + ext.native());
        if (!fs::exists(candidate, ec)) return candidate;
    }
    return wanted.parent_path() / (stem.native() + L" " + std::to_wstring(steadyUs()) + ext.native());
}

}  // namespace fd
