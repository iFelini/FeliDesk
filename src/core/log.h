// Minimal thread-safe file logger. Secrets (codes, passwords, keys) must never be logged.
#pragma once
#include <filesystem>
#include <format>
#include <string>

namespace fd {

void logInit(const std::filesystem::path& file, bool alsoStderr = false);
void logWrite(const char* level, const std::string& line);

}  // namespace fd

#define FD_INFO(...) ::fd::logWrite("INFO ", std::format(__VA_ARGS__))
#define FD_WARN(...) ::fd::logWrite("WARN ", std::format(__VA_ARGS__))
#define FD_ERROR(...) ::fd::logWrite("ERROR", std::format(__VA_ARGS__))
