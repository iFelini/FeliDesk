// Updates from the releases of a public GitHub repository, read without any account. A release
// is installed only if its setup carries a signature made with the publisher's own key, for
// exactly that version, and only when the user asks.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#ifdef _WIN32
#include "update/http.h"
#else
#include <vector>

#include "core/util.h"
#endif

namespace fd::update {

enum class State {
    Unavailable,  // portable copy, or built without update settings
    Checking,
    UpToDate,
    Available,
    Downloading,
    Installing,  // the new version is being started in place of this one
};

struct Snapshot {
    State state = State::Unavailable;
    std::string latest;  // newer version, when known
    int percent = 0;
    // "network", "access" (no release to be seen), "limit" (too many requests from this
    // network), "signature", "write", "launch"; empty if all is well
    std::string error;
};

#ifndef _WIN32
// One download over HTTPS, written to a file. On Linux `curl` does it unless a test replaces it.
struct Request {
    std::string url;
    bool asset = false;  // the bytes of a release file, not the description of the releases
    fs::path file;       // where the answer is written
    size_t limit = 0;    // largest answer accepted
};
// Returns the status of the answer (0: no answer). `progress` is told the bytes received so far.
using Transport = std::function<int(const Request&, const std::function<void(uint64_t)>& progress,
                                    const std::atomic<bool>& stop)>;
int curlExchange(const Request& request, const std::function<void(uint64_t)>& progress, const std::atomic<bool>& stop);
#endif

struct Options {
    fs::path dataDirectory;
    std::string currentVersion;
    std::string repository;  // "owner/name"
    Bytes publicKey;         // of the publisher
    bool enabled = true;
    Transport transport;                                // HTTPS unless a test replaces it
#ifndef _WIN32
    fs::path appImage;  // the AppImage this program runs from; empty: it is not updated by itself
#endif
    std::function<bool(const fs::path& setup)> launch;  // runs the setup (Linux: starts the new AppImage)
    unsigned pollUnitMs = 1000;                          // tests shorten the waits
};

// What a release signature covers.
std::string signedMessage(const std::string& version, const std::string& sha256Hex);
// The same for the AppImage of Linux: one cannot be taken for the other.
inline std::string signedAppImageMessage(const std::string& version, const std::string& sha256Hex) {
    return "FeliDesk-update-linux-v1\n" + version + "\n" + sha256Hex;
}
// Negative, zero or positive as `a` is older, equal or newer than `b`; versions are "x.y.z".
std::optional<int> compareVersions(const std::string& a, const std::string& b);
#ifdef _WIN32
// SHA-256 of an open file as hexadecimal text; empty on error.
std::string hashFile(HANDLE file);
#endif

class Updater {
public:
    Updater(Options options, std::function<void()> changed);
    ~Updater();

    Snapshot snapshot() const;
    void check();
    void install();

private:
    enum class Command { None, Check, Install };
    struct Release {
        std::string version, setupUrl, signatureUrl;
        uint64_t size = 0;
    };

    void run();
    void post(Command command);
    void set(const std::function<void(Snapshot&)>& change);
    void doCheck();
    void doInstall();
#ifdef _WIN32
    HttpResponse send(HttpRequest request) const;
#endif

    Options options_;
    std::function<void()> changed_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    Snapshot snapshot_;
    Command pending_ = Command::None;
    std::atomic<bool> stop_{false};
    std::optional<Release> release_;
    std::thread thread_;
};

}  // namespace fd::update
