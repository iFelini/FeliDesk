#include "core/log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <mutex>

namespace fd {
namespace {
std::mutex gMutex;
FILE* gFile = nullptr;
bool gStderr = false;
std::filesystem::path gPath;
constexpr long long kMaxBytes = 2 * 1024 * 1024;

// With gMutex held: opens the file, setting a full one aside first.
void openFile() {
    std::error_code ec;
    if (std::filesystem::exists(gPath, ec) && std::filesystem::file_size(gPath, ec) > kMaxBytes) {
        auto old = gPath;
        old += ".old";
#ifdef _WIN32
        MoveFileExW(gPath.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
        std::filesystem::rename(gPath, old, ec);
#endif
    }
#ifdef _WIN32
    gFile = _wfsopen(gPath.c_str(), L"ab", _SH_DENYWR);
#else
    gFile = std::fopen(gPath.c_str(), "ab");
    if (gFile) ::fchmod(::fileno(gFile), 0600);  // the log is for its owner only
#endif
}

long long fileSize(FILE* f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return ftello(f);
#endif
}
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
    gPath = file;
    openFile();
}

void logWrite(const char* level, const std::string& line) {
    char head[64];
#ifdef _WIN32
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::snprintf(head, sizeof head, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s ", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, t.wMilliseconds, level);
#else
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm t{};
    localtime_r(&now.tv_sec, &t);
    std::snprintf(head, sizeof head, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s ", t.tm_year + 1900, t.tm_mon + 1,
                  t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, static_cast<int>(now.tv_nsec / 1000000), level);
#endif
    std::lock_guard lock(gMutex);
    if (gFile) {
        std::fprintf(gFile, "%s%s\n", head, line.c_str());
        std::fflush(gFile);
        if (fileSize(gFile) > kMaxBytes) {
            fclose(gFile);
            openFile();
        }
    }
    if (gStderr) std::fprintf(stderr, "%s%s\n", head, line.c_str());
}

}  // namespace fd
