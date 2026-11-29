#include "core/log.h"

#include <windows.h>

#include <cstdio>
#include <mutex>

namespace fd {
namespace {
std::mutex gMutex;
FILE* gFile = nullptr;
bool gStderr = false;
}  // namespace

void logInit(const std::filesystem::path& file, bool alsoStderr) {
    std::lock_guard lock(gMutex);
    gStderr = alsoStderr;
    if (gFile) {
        fclose(gFile);
        gFile = nullptr;
    }
    if (file.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (std::filesystem::exists(file, ec) && std::filesystem::file_size(file, ec) > 2 * 1024 * 1024) {
        auto old = file;
        old += L".old";
        MoveFileExW(file.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    gFile = _wfsopen(file.c_str(), L"ab", _SH_DENYWR);
}

void logWrite(const char* level, const std::string& line) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char head[64];
    std::snprintf(head, sizeof head, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s ", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, t.wMilliseconds, level);
    std::lock_guard lock(gMutex);
    if (gFile) {
        std::fprintf(gFile, "%s%s\n", head, line.c_str());
        std::fflush(gFile);
    }
    if (gStderr) std::fprintf(stderr, "%s%s\n", head, line.c_str());
}

}  // namespace fd
