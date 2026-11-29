// Two-way transfer of files and folders over the reliable "file" channel, with progress,
// cancellation and SHA-256 verification of every file.
#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <json.hpp>

#include "core/util.h"

namespace fd::files {

using Json = nlohmann::json;

enum class TransferState { Waiting, Offered, Active, Verifying, Completed, Failed, Cancelled };

struct TransferInfo {
    uint32_t id = 0;
    bool outgoing = false;
    std::string label;  // first item name
    int files = 0;
    uint64_t total = 0;
    uint64_t done = 0;
    double bytesPerSecond = 0;
    TransferState state = TransferState::Waiting;
    std::string error;  // error code: "denied", "space", "read", "write", "hash", "invalid", "lost"
    fs::path destination;  // incoming only
};

struct RemoteEntry {
    std::string name;
    std::string path;
    bool directory = false;
    uint64_t size = 0;
};

struct RemoteListing {
    uint32_t request = 0;
    std::string path;
    std::string parent;
    bool truncated = false;
    bool failed = false;
    std::vector<RemoteEntry> entries;
};

class TransferManager {
public:
    struct Hooks {
        std::function<bool(const void* data, size_t size)> send;
        std::function<size_t()> buffered;
        std::function<fs::path()> downloadDir;
        std::function<bool()> allowed;  // current "files" permission
        std::function<void()> changed;
    };
    // `host` managers answer browse and download requests and accept uploads at once;
    // the viewer asks its user before accepting files it did not request.
    TransferManager(bool host, Hooks hooks);
    ~TransferManager();

    void sendPaths(const std::vector<fs::path>& paths, bool requested = false);
    void respond(uint32_t id, bool accept);
    void cancel(uint32_t id);
    void dismiss(uint32_t id);
    void handleMessage(const uint8_t* data, size_t size);  // network thread
    void abortAll(const std::string& reason);

    void browse(const std::string& path);  // viewer -> host
    void download(const std::vector<std::string>& remotePaths);
    RemoteListing listing() const;
    std::vector<TransferInfo> transfers() const;

private:
    struct SourceFile {
        fs::path path;
        std::string relative;
        uint64_t size = 0;
        bool directory = false;
    };
    struct Outgoing {
        TransferInfo info;
        std::vector<SourceFile> files;
        bool requested = false;
        bool accepted = false;
        std::atomic<bool> cancelled{false};
    };
    struct TargetFile {
        std::string relative;
        fs::path finalPath, partPath;
        uint64_t size = 0;
        uint64_t received = 0;
        bool directory = false;
        bool done = false;
    };
    struct Incoming {
        TransferInfo info;
        std::vector<TargetFile> files;
        HANDLE handle = INVALID_HANDLE_VALUE;
        int open = -1;
        std::shared_ptr<void> hash;
        int failed = 0;
    };

    void worker();
    void transmit(const std::shared_ptr<Outgoing>& job);
    void sendJson(const Json& j);
    void onJson(const Json& j);
    void onData(const uint8_t* data, size_t size);
    void onOffer(const Json& j);
    void startIncoming(Incoming& in);
    void failIncoming(Incoming& in, const std::string& error, bool notify);
    void closeFile(Incoming& in, bool discard);
    void list(uint32_t request, const std::string& path);
    void notify(bool force = true);
    static void progress(TransferInfo& info, uint64_t added);

    const bool host_;
    Hooks hooks_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::map<uint32_t, std::shared_ptr<Outgoing>> outgoing_;
    std::map<uint32_t, std::unique_ptr<Incoming>> incoming_;
    std::deque<uint32_t> queue_;
    RemoteListing listing_;
    uint32_t nextId_ = 1;
    uint32_t nextRequest_ = 1;
    int expectedPulls_ = 0;
    uint64_t lastNotify_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace fd::files
