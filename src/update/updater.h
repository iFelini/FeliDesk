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

#include "update/http.h"

namespace fd::update {

enum class State {
    Unavailable,  // portable copy, or built without update settings
    Checking,
    UpToDate,
    Available,
    Downloading,
    Installing,  // the setup is running and will restart the program
};

struct Snapshot {
    State state = State::Unavailable;
    std::string latest;  // newer version, when known
    int percent = 0;
    // "network", "access" (no release to be seen), "limit" (too many requests from this
    // network), "signature", "write", "launch"; empty if all is well
    std::string error;
};

struct Options {
    fs::path dataDirectory;
    std::string currentVersion;
    std::string repository;  // "owner/name"
    Bytes publicKey;         // of the publisher
    bool enabled = true;
    Transport transport;                                 // HTTPS unless a test replaces it
    std::function<bool(const fs::path& setup)> launch;  // runs the setup
    unsigned pollUnitMs = 1000;                          // tests shorten the waits
};

// What a release signature covers.
std::string signedMessage(const std::string& version, const std::string& sha256Hex);
// Negative, zero or positive as `a` is older, equal or newer than `b`; versions are "x.y.z".
std::optional<int> compareVersions(const std::string& a, const std::string& b);
// SHA-256 of an open file as hexadecimal text; empty on error.
std::string hashFile(HANDLE file);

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
    };

    void run();
    void post(Command command);
    void set(const std::function<void(Snapshot&)>& change);
    void doCheck();
    void doInstall();
    HttpResponse send(HttpRequest request) const;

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
