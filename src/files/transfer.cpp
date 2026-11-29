#include "files/transfer.h"

#include <knownfolders.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "files/share.h"

namespace fd::files {
namespace {

constexpr size_t kChunk = 32 * 1024;
constexpr size_t kBufferLimit = 768 * 1024;  // leaves bandwidth for video and input
constexpr size_t kMaxItems = 5000;
constexpr size_t kMaxListing = 1500;
constexpr char kJsonFrame = 'J';
constexpr char kDataFrame = 'D';

#pragma pack(push, 1)
struct DataHeader {
    char type;
    uint32_t transfer;
    uint32_t file;
    uint64_t offset;
};
#pragma pack(pop)

// Remote requests may only name files on lettered drives. Network (UNC) and device paths
// are refused: opening them would let the other side make this PC authenticate elsewhere.
bool onLocalDrive(const fs::path& p) {
    const std::wstring& s = p.native();
    return s.size() >= 3 && iswalpha(s[0]) && s[1] == L':' && (s[2] == L'\\' || s[2] == L'/');
}

struct Rate {
    uint64_t at = 0, bytes = 0;
};

}  // namespace

TransferManager::TransferManager(bool host, Hooks hooks) : host_(host), hooks_(std::move(hooks)) {
    // The two sides allocate ids from disjoint ranges.
    nextId_ = host_ ? 1000001u : 1u;
    thread_ = std::thread([this] { worker(); });
}

TransferManager::~TransferManager() {
    stop_ = true;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, job] : outgoing_) job->cancelled = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    for (auto& [_, in] : incoming_) closeFile(*in, true);
}

void TransferManager::notify(bool force) {
    const uint64_t now = steadyMs();
    if (!force && now - lastNotify_ < 100) return;
    lastNotify_ = now;
    if (hooks_.changed) hooks_.changed();
}

void TransferManager::progress(TransferInfo& info, uint64_t added) {
    // exponential average over ~0.5 s windows
    static thread_local std::map<uint32_t, Rate> rates;
    Rate& r = rates[info.id];
    const uint64_t now = steadyMs();
    info.done += added;
    if (!r.at) r = {now, info.done};
    if (now - r.at >= 500) {
        const double v = (info.done - r.bytes) * 1000.0 / (now - r.at);
        info.bytesPerSecond = info.bytesPerSecond == 0 ? v : info.bytesPerSecond * 0.6 + v * 0.4;
        r = {now, info.done};
    }
}

void TransferManager::sendJson(const Json& j) {
    std::string s = std::string(1, kJsonFrame) + j.dump(-1, ' ', false, Json::error_handler_t::replace);
    hooks_.send(s.data(), s.size());
}

std::vector<TransferInfo> TransferManager::transfers() const {
    std::lock_guard lock(mutex_);
    std::vector<TransferInfo> out;
    for (const auto& [_, o] : outgoing_) out.push_back(o->info);
    for (const auto& [_, i] : incoming_) out.push_back(i->info);
    return out;
}

RemoteListing TransferManager::listing() const {
    std::lock_guard lock(mutex_);
    return listing_;
}

bool TransferManager::permitted(const fs::path& share) const {
    if (!host_) return hooks_.allowed();
    // outside the shared folder the host needs the permission on the whole file system
    return share.empty() ? hooks_.fullAccess() : hooks_.sharedRoot() == share;
}

void TransferManager::sendPaths(const std::vector<fs::path>& paths, bool requested, const std::string& destination,
                                const fs::path& source) {
    if (!permitted(source) || paths.empty()) return;
    auto job = std::make_shared<Outgoing>();
    job->requested = requested;
    job->source = source;
    job->info.outgoing = true;
    std::error_code ec;
    auto add = [&](const fs::path& p, const std::string& relative, bool directory) {
        SourceFile f;
        f.path = p;
        f.relative = relative;
        f.directory = directory;
        if (!directory) {
            std::error_code sizeError;
            f.size = fs::file_size(p, sizeError);
            if (sizeError) f.size = 0;
            job->info.total += f.size;
            ++job->info.files;
        }
        job->files.push_back(std::move(f));
    };
    for (const fs::path& root : paths) {
        fs::path name = root.filename();
        if (name.empty()) name = root.parent_path().filename();
        if (name.empty()) continue;  // a whole drive is not transferable
        if (job->info.label.empty()) job->info.label = pathUtf8(name);
        if (fs::is_directory(root, ec)) {
            add(root, pathUtf8(name), true);
            // symbolic links and junctions are not followed
            fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
            for (; !ec && it != end && job->files.size() <= kMaxItems; it.increment(ec)) {
                const DWORD attributes = GetFileAttributesW(it->path().c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES ||
                    ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) && isLink(it->path()))) {
                    if (it->is_directory(ec)) it.disable_recursion_pending();
                    continue;
                }
                const std::string rel = pathUtf8(name / it->path().lexically_relative(root));
                add(it->path(), rel, (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            }
        } else if (fs::is_regular_file(root, ec)) {
            add(root, pathUtf8(name), false);
        }
    }
    {
        std::lock_guard lock(mutex_);
        job->info.id = nextId_++;
        if (job->files.empty()) {
            job->info.state = TransferState::Failed;
            job->info.error = "read";
        } else if (job->files.size() > kMaxItems) {
            job->info.state = TransferState::Failed;
            job->info.error = "toomany";
        } else {
            job->info.state = TransferState::Offered;
        }
        outgoing_[job->info.id] = job;
    }
    if (job->info.state == TransferState::Offered) {
        Json list = Json::array();
        for (const auto& f : job->files) list.push_back({{"p", f.relative}, {"s", f.size}, {"d", f.directory}});
        Json offer = {{"op", "offer"}, {"tid", job->info.id}, {"files", std::move(list)}, {"pull", requested}};
        if (!destination.empty()) offer["dest"] = destination;
        const std::string text = offer.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (text.size() > 7 * 1024 * 1024) {
            std::lock_guard lock(mutex_);
            job->info.state = TransferState::Failed;
            job->info.error = "toomany";
        } else {
            sendJson(offer);
        }
    }
    notify();
}

uint32_t TransferManager::sendChatFile(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return 0;
    const uint64_t size = fs::file_size(file, ec);
    if (ec || size > kMaxChatFile) return 0;
    auto job = std::make_shared<Outgoing>();
    job->chat = job->info.chat = true;
    job->info.outgoing = true;
    job->info.label = pathUtf8(file.filename());
    job->info.files = 1;
    job->info.total = size;
    job->info.file = file;
    job->info.state = TransferState::Offered;
    job->files.push_back({file, job->info.label, size, false});
    {
        std::lock_guard lock(mutex_);
        job->info.id = nextId_++;
        outgoing_[job->info.id] = job;
    }
    sendJson({{"op", "offer"},
              {"tid", job->info.id},
              {"files", Json::array({{{"p", job->info.label}, {"s", size}, {"d", false}}})},
              {"chat", true}});
    notify();
    return job->info.id;
}

void TransferManager::onChatOffer(const Json& j) {
    const uint32_t tid = j.value("tid", 0u);
    auto reject = [&](const char* reason) { sendJson({{"op", "reject"}, {"tid", tid}, {"error", reason}}); };
    const Json files = j.value("files", Json::array());
    if (!files.is_array() || files.size() != 1 || files[0].value("d", false)) return reject("invalid");
    const std::string name = files[0].value("p", "");
    const uint64_t size = files[0].value("s", 0ull);
    auto in = std::make_unique<Incoming>();
    in->chat = in->info.chat = true;
    in->base = hooks_.downloadDir() / L"Chat";
    // a bare file name: no folders
    if (name.find_first_of("/\\") != std::string::npos || !safeJoin(in->base, name) || size > kMaxChatFile)
        return reject("invalid");
    in->info.id = tid;
    in->info.label = name;
    in->info.files = 1;
    in->info.total = size;
    in->files.push_back({name, {}, {}, size, 0, false, false});
    bool automatic = false;
    {
        std::lock_guard lock(mutex_);
        if (incoming_.contains(tid) || incoming_.size() > 200) return reject("invalid");
        if (isPicture(utf8Path(name)) && size <= kMaxChatPicture && autoPictures_ < 60) {
            ++autoPictures_;
            automatic = true;
        }
        in->info.state = TransferState::Offered;
        incoming_[tid] = std::move(in);
    }
    if (hooks_.chatFile) hooks_.chatFile(tid, name, size);
    if (automatic)
        respond(tid, true);
    else
        notify();
}

void TransferManager::cancel(uint32_t id) {
    bool send = false;
    {
        std::lock_guard lock(mutex_);
        if (auto it = outgoing_.find(id); it != outgoing_.end()) {
            auto& info = it->second->info;
            if (info.state == TransferState::Completed || info.state == TransferState::Failed) return;
            it->second->cancelled = true;
            info.state = TransferState::Cancelled;
            send = true;
        } else if (auto in = incoming_.find(id); in != incoming_.end()) {
            auto& info = in->second->info;
            if (info.state == TransferState::Completed || info.state == TransferState::Failed) return;
            closeFile(*in->second, true);
            info.state = TransferState::Cancelled;
            send = true;
        }
    }
    if (send) sendJson({{"op", "cancel"}, {"tid", id}});
    cv_.notify_all();
    notify();
}

void TransferManager::dismiss(uint32_t id) {
    {
        std::lock_guard lock(mutex_);
        auto finished = [](TransferState s) {
            return s == TransferState::Completed || s == TransferState::Failed || s == TransferState::Cancelled;
        };
        if (auto it = outgoing_.find(id); it != outgoing_.end() && finished(it->second->info.state))
            outgoing_.erase(it);
        if (auto in = incoming_.find(id); in != incoming_.end() && finished(in->second->info.state))
            incoming_.erase(in);
    }
    notify();
}

void TransferManager::abortAll(const std::string& reason) {
    {
        std::lock_guard lock(mutex_);
        auto live = [](TransferState s) {
            return s == TransferState::Waiting || s == TransferState::Offered || s == TransferState::Active ||
                   s == TransferState::Verifying;
        };
        for (auto& [_, o] : outgoing_)
            if (live(o->info.state) && !(reason == "denied" && o->chat)) {
                o->cancelled = true;
                o->info.state = TransferState::Failed;
                o->info.error = reason;
            }
        for (auto& [_, in] : incoming_)
            if (live(in->info.state) && !(reason == "denied" && in->chat)) {
                closeFile(*in, true);
                in->info.state = TransferState::Failed;
                in->info.error = reason;
            }
        queue_.clear();
        expectedPulls_ = 0;
    }
    cv_.notify_all();
    notify();
}

void TransferManager::worker() {
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!stop_) {
        std::shared_ptr<Outgoing> job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) break;
            auto it = outgoing_.find(queue_.front());
            queue_.pop_front();
            if (it != outgoing_.end() && !it->second->cancelled) job = it->second;
        }
        if (job) transmit(job);
    }
    CoUninitialize();
}

void TransferManager::transmit(const std::shared_ptr<Outgoing>& job) {
    auto fail = [&](const char* reason) {
        {
            std::lock_guard lock(mutex_);
            job->info.state = TransferState::Failed;
            job->info.error = reason;
        }
        sendJson({{"op", "cancel"}, {"tid", job->info.id}, {"error", reason}});
        notify();
    };
    {
        std::lock_guard lock(mutex_);
        job->info.state = TransferState::Active;
    }
    notify();
    std::vector<uint8_t> packet(sizeof(DataHeader) + kChunk);
    for (uint32_t index = 0; index < job->files.size(); ++index) {
        const SourceFile& f = job->files[index];
        if (f.directory) continue;
        HANDLE h = CreateFileW(f.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return fail("read");
        // checked on the open file itself, so nothing can be swapped in between
        if (!job->source.empty() && !handleInside(h, job->source)) {
            CloseHandle(h);
            return fail("denied");
        }
        crypto::Sha256 hash;
        uint64_t offset = 0;
        bool ok = true;
        while (offset < f.size) {
            // flow control: wait until the channel drains
            while (hooks_.buffered() > kBufferLimit && !job->cancelled && !stop_) Sleep(2);
            if (job->cancelled || stop_ || (!job->chat && !permitted(job->source))) {
                CloseHandle(h);
                if (!job->cancelled && !stop_) fail("denied");
                return;
            }
            DWORD read = 0;
            const DWORD want = static_cast<DWORD>(std::min<uint64_t>(kChunk, f.size - offset));
            if (!ReadFile(h, packet.data() + sizeof(DataHeader), want, &read, nullptr) || read == 0) {
                ok = false;
                break;
            }
            DataHeader head{kDataFrame, job->info.id, index, offset};
            memcpy(packet.data(), &head, sizeof head);
            hash.update(packet.data() + sizeof head, read);
            if (!hooks_.send(packet.data(), sizeof head + read)) {
                CloseHandle(h);
                if (!job->cancelled) fail("lost");
                return;
            }
            offset += read;
            {
                std::lock_guard lock(mutex_);
                progress(job->info, read);
            }
            notify(false);
        }
        CloseHandle(h);
        if (!ok) return fail("read");  // the file shrank or could not be read
        auto digest = hash.finish();
        sendJson({{"op", "fend"}, {"tid", job->info.id}, {"i", index}, {"hash", hexEncode(digest.data(), 32)}});
    }
    {
        std::lock_guard lock(mutex_);
        if (job->cancelled) return;
        job->info.state = TransferState::Verifying;
    }
    sendJson({{"op", "end"}, {"tid", job->info.id}});
    notify();
}

void TransferManager::handleMessage(const uint8_t* data, size_t size) {
    if (size < 2) return;
    try {
        if (data[0] == kDataFrame) {
            onData(data, size);
        } else if (data[0] == kJsonFrame) {
            Json j = parseJson({reinterpret_cast<const char*>(data + 1), size - 1});
            if (j.is_object()) onJson(j);
        }
    } catch (const std::exception& e) {
        FD_WARN("file transfer: {}", e.what());
    }
}

void TransferManager::onJson(const Json& j) {
    const std::string op = j.value("op", "");
    const uint32_t tid = j.value("tid", 0u);
    if (op == "offer") {
        if (j.value("chat", false))
            onChatOffer(j);
        else
            onOffer(j);
    } else if (op == "accept" || op == "reject") {
        {
            std::lock_guard lock(mutex_);
            auto it = outgoing_.find(tid);
            if (it == outgoing_.end() || it->second->info.state != TransferState::Offered) return;
            if (op == "accept") {
                it->second->info.state = TransferState::Waiting;
                queue_.push_back(tid);
            } else {
                it->second->info.state = TransferState::Failed;
                it->second->info.error = j.value("error", "denied");
            }
        }
        cv_.notify_all();
        notify();
    } else if (op == "cancel") {
        {
            std::lock_guard lock(mutex_);
            const std::string error = j.value("error", "");
            if (auto it = outgoing_.find(tid); it != outgoing_.end()) {
                it->second->cancelled = true;
                if (it->second->info.state != TransferState::Completed) {
                    it->second->info.state = error.empty() ? TransferState::Cancelled : TransferState::Failed;
                    it->second->info.error = error;
                }
            }
            if (auto in = incoming_.find(tid); in != incoming_.end())
                if (in->second->info.state != TransferState::Completed) {
                    closeFile(*in->second, true);
                    in->second->info.state = error.empty() ? TransferState::Cancelled : TransferState::Failed;
                    in->second->info.error = error;
                }
        }
        cv_.notify_all();
        notify();
    } else if (op == "fend") {
        std::lock_guard lock(mutex_);
        auto in = incoming_.find(tid);
        if (in == incoming_.end() || in->second->info.state != TransferState::Active) return;
        Incoming& t = *in->second;
        const uint32_t index = j.value("i", UINT32_MAX);
        if (index >= t.files.size() || t.files[index].directory || t.files[index].done) return;
        TargetFile& f = t.files[index];
        if (t.open != static_cast<int>(index)) {
            if (f.size != 0) return failIncoming(t, "invalid", true);
            // empty files carry no data packets
            closeFile(t, true);
            t.handle = CreateFileW(f.partPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (t.handle == INVALID_HANDLE_VALUE) return failIncoming(t, "write", true);
            t.open = static_cast<int>(index);
            if (!t.share.empty() && !handleInside(t.handle, t.share)) return failIncoming(t, "denied", true);
            t.hash = std::make_shared<crypto::Sha256>();
            t.open = static_cast<int>(index);
        }
        auto digest = std::static_pointer_cast<crypto::Sha256>(t.hash)->finish();
        const bool good = f.received == f.size && hexEncode(digest.data(), 32) == j.value("hash", "");
        closeFile(t, !good);
        if (good) {
            const fs::path target = uniquePath(f.finalPath);
            if (MoveFileW(f.partPath.c_str(), target.c_str())) {
                f.done = true;
                if (t.info.file.empty()) t.info.file = target;
                // mark of the web: Windows treats the file as coming from another computer
                static constexpr char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
                std::wstring ads = target.native() + L":Zone.Identifier";
                HANDLE z = CreateFileW(ads.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                if (z != INVALID_HANDLE_VALUE) {
                    DWORD n;
                    WriteFile(z, zone, sizeof zone - 1, &n, nullptr);
                    CloseHandle(z);
                }
            } else {
                DeleteFileW(f.partPath.c_str());
                ++t.failed;
            }
        } else {
            DeleteFileW(f.partPath.c_str());
            ++t.failed;
        }
    } else if (op == "end") {
        int failed = 0;
        {
            std::lock_guard lock(mutex_);
            auto in = incoming_.find(tid);
            if (in == incoming_.end() || in->second->info.state != TransferState::Active) return;
            Incoming& t = *in->second;
            closeFile(t, true);
            for (const auto& f : t.files)
                if (!f.directory && !f.done) ++failed;
            t.info.state = failed ? TransferState::Failed : TransferState::Completed;
            t.info.error = failed ? "hash" : "";
        }
        sendJson({{"op", "result"}, {"tid", tid}, {"failed", failed}});
        notify();
    } else if (op == "result") {
        {
            std::lock_guard lock(mutex_);
            auto it = outgoing_.find(tid);
            if (it == outgoing_.end() || it->second->info.state != TransferState::Verifying) return;
            const bool ok = j.value("failed", 1) == 0;
            it->second->info.state = ok ? TransferState::Completed : TransferState::Failed;
            it->second->info.error = ok ? "" : "hash";
        }
        notify();
    } else if (op == "ls" && host_) {
        list(j.value("req", 0u), j.value("path", ""));
    } else if (op == "ls_r" && !host_) {
        {
            std::lock_guard lock(mutex_);
            if (j.value("req", 0u) != listing_.request) return;
            listing_.path = j.value("path", "");
            listing_.parent = j.value("parent", "");
            listing_.top = j.value("top", listing_.path.empty());
            listing_.truncated = j.value("truncated", false);
            listing_.failed = j.value("failed", false);
            listing_.entries.clear();
            for (const Json& e : j.value("entries", Json::array())) {
                if (listing_.entries.size() >= kMaxListing) break;
                listing_.entries.push_back(
                    {e.value("n", ""), e.value("p", ""), e.value("d", false), e.value("s", 0ull)});
            }
        }
        notify();
    } else if (op == "pull" && host_) {
        if (!hooks_.allowed()) return;
        const fs::path share = hooks_.sharedRoot();
        const bool shareUsable = !share.empty() && hooks_.shareable(share);
        std::vector<fs::path> anywhere, inShare;
        for (const Json& p : j.value("paths", Json::array())) {
            if (!p.is_string() || anywhere.size() + inShare.size() >= 256) continue;
            const std::string text = p.get<std::string>();
            if (isSharedPath(text)) {
                if (!shareUsable) continue;
                if (const auto path = resolveShared(share, text)) {
                    // the folder itself is sent as its content
                    if (text.size() == kShareScheme.size()) {
                        std::error_code ec;
                        for (const auto& e : fs::directory_iterator(*path, ec))
                            if (inShare.size() < 256 && pathInside(e.path(), share)) inShare.push_back(e.path());
                    } else {
                        inShare.push_back(*path);
                    }
                }
            } else {
                const fs::path path = utf8Path(text);
                if (hooks_.fullAccess() && onLocalDrive(path)) anywhere.push_back(path);
            }
        }
        sendPaths(anywhere, true);
        if (!inShare.empty()) sendPaths(inShare, true, {}, share);
    }
}

void TransferManager::onOffer(const Json& j) {
    const uint32_t tid = j.value("tid", 0u);
    auto reject = [&](const char* reason) { sendJson({{"op", "reject"}, {"tid", tid}, {"error", reason}}); };
    if (!hooks_.allowed()) return reject("denied");
    const Json files = j.value("files", Json::array());
    if (!files.is_array() || files.empty() || files.size() > kMaxItems) return reject("invalid");
    auto in = std::make_unique<Incoming>();
    in->info.id = tid;
    const std::string destination = j.value("dest", "");
    if (host_ && (!destination.empty() || !hooks_.fullAccess())) {
        // into the shared folder: the one asked for, or its top level
        const fs::path share = hooks_.sharedRoot();
        if (share.empty() || !hooks_.shareable(share)) return reject("denied");
        const auto folder = resolveShared(share, destination.empty() ? std::string(kShareScheme) : destination);
        std::error_code ec;
        if (!folder || !fs::is_directory(*folder, ec)) return reject("denied");
        in->base = *folder;
        in->share = share;
    } else {
        in->base = hooks_.downloadDir();
    }
    const fs::path base = in->base;
    for (const Json& f : files) {
        TargetFile t;
        t.relative = f.value("p", "");
        t.size = f.value("s", 0ull);
        t.directory = f.value("d", false);
        if (!safeJoin(base, t.relative) || t.size > (1ull << 42)) return reject("invalid");
        if (in->info.label.empty()) in->info.label = t.relative;
        if (!t.directory) {
            ++in->info.files;
            in->info.total += t.size;
        }
        in->files.push_back(std::move(t));
    }
    bool autoAccept = host_;
    {
        std::lock_guard lock(mutex_);
        if (incoming_.contains(tid) || incoming_.size() > 200) return reject("invalid");
        if (!host_ && j.value("pull", false) && expectedPulls_ > 0) {
            --expectedPulls_;
            autoAccept = true;
        }
        in->info.state = TransferState::Offered;
        incoming_[tid] = std::move(in);
    }
    if (autoAccept)
        respond(tid, true);
    else
        notify();
}

void TransferManager::respond(uint32_t id, bool accept) {
    std::string error;
    {
        std::lock_guard lock(mutex_);
        auto it = incoming_.find(id);
        if (it == incoming_.end() || it->second->info.state != TransferState::Offered) return;
        Incoming& in = *it->second;
        if (!accept || (!in.chat && !permitted(in.share))) {
            in.info.state = TransferState::Cancelled;
            error = "denied";
        } else {
            startIncoming(in);
            if (in.info.state != TransferState::Active) error = in.info.error;
        }
    }
    if (error.empty())
        sendJson({{"op", "accept"}, {"tid", id}});
    else
        sendJson({{"op", "reject"}, {"tid", id}, {"error", error}});
    notify();
}

// Called with mutex_ held: prepares folders and decides final names.
void TransferManager::startIncoming(Incoming& in) {
    const fs::path base = in.base;
    std::error_code ec;
    fs::create_directories(base, ec);
    const auto space = fs::space(base, ec);
    if (ec || space.available < in.info.total + (64ull << 20)) {
        in.info.state = TransferState::Failed;
        in.info.error = ec ? "write" : "space";
        return;
    }
    std::map<std::string, std::string> renamed;  // top level name -> unique name
    for (auto& f : in.files) {
        const size_t slash = f.relative.find_first_of("/\\");
        const std::string top = f.relative.substr(0, slash);
        auto it = renamed.find(top);
        if (it == renamed.end()) {
            const auto wanted = safeJoin(base, top);
            if (!wanted) {
                in.info.state = TransferState::Failed;
                in.info.error = "invalid";
                return;
            }
            it = renamed.emplace(top, pathUtf8(uniquePath(*wanted).filename())).first;
        }
        const std::string rel = it->second + (slash == std::string::npos ? "" : f.relative.substr(slash));
        const auto target = safeJoin(base, rel);
        if (!target) {
            in.info.state = TransferState::Failed;
            in.info.error = "invalid";
            return;
        }
        f.finalPath = *target;
        f.partPath = *target;
        f.partPath += L"." + std::to_wstring(in.info.id) + L".fdpart";
        const fs::path folder = f.directory ? f.finalPath : f.finalPath.parent_path();
        if (!in.share.empty()) {
            // a junction already inside the shared folder must not lead the files outside:
            // look at the deepest folder that exists before creating anything below it
            fs::path existing = folder;
            while (!fs::exists(existing, ec) && existing.has_relative_path()) existing = existing.parent_path();
            if (!pathInside(existing, in.share)) {
                in.info.state = TransferState::Failed;
                in.info.error = "denied";
                return;
            }
        }
        fs::create_directories(folder, ec);
        if (ec) {
            in.info.state = TransferState::Failed;
            in.info.error = "write";
            return;
        }
    }
    in.info.destination = base;
    in.info.state = TransferState::Active;
}

void TransferManager::closeFile(Incoming& in, bool discard) {
    if (in.handle != INVALID_HANDLE_VALUE) {
        CloseHandle(in.handle);
        in.handle = INVALID_HANDLE_VALUE;
        if (discard && in.open >= 0) DeleteFileW(in.files[in.open].partPath.c_str());
    }
    in.open = -1;
    in.hash.reset();
}

void TransferManager::failIncoming(Incoming& in, const std::string& error, bool send) {
    closeFile(in, true);
    in.info.state = TransferState::Failed;
    in.info.error = error;
    if (send) sendJson({{"op", "cancel"}, {"tid", in.info.id}, {"error", error}});
}

void TransferManager::onData(const uint8_t* data, size_t size) {
    if (size <= sizeof(DataHeader)) return;
    DataHeader h;
    memcpy(&h, data, sizeof h);
    const size_t n = size - sizeof h;
    {
        std::lock_guard lock(mutex_);
        auto it = incoming_.find(h.transfer);
        if (it == incoming_.end() || it->second->info.state != TransferState::Active) return;
        Incoming& in = *it->second;
        if (!in.chat && !permitted(in.share)) return failIncoming(in, "denied", true);
        if (h.file >= in.files.size()) return failIncoming(in, "invalid", true);
        TargetFile& f = in.files[h.file];
        if (f.directory || f.done || h.offset != f.received || n > f.size - f.received)
            return failIncoming(in, "invalid", true);
        if (in.open != static_cast<int>(h.file)) {
            if (h.offset != 0) return failIncoming(in, "invalid", true);
            closeFile(in, true);
            in.handle = CreateFileW(f.partPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (in.handle == INVALID_HANDLE_VALUE) return failIncoming(in, "write", true);
            in.open = static_cast<int>(h.file);
            if (!in.share.empty() && !handleInside(in.handle, in.share)) return failIncoming(in, "denied", true);
            in.hash = std::make_shared<crypto::Sha256>();
        }
        DWORD written = 0;
        if (!WriteFile(in.handle, data + sizeof h, static_cast<DWORD>(n), &written, nullptr) || written != n)
            return failIncoming(in, "write", true);
        std::static_pointer_cast<crypto::Sha256>(in.hash)->update(data + sizeof h, n);
        f.received += n;
        progress(in.info, n);
    }
    notify(false);
}

void TransferManager::browse(const std::string& path) {
    uint32_t request;
    {
        std::lock_guard lock(mutex_);
        request = nextRequest_++;
        listing_.request = request;
    }
    sendJson({{"op", "ls"}, {"req", request}, {"path", path}});
}

void TransferManager::download(const std::vector<std::string>& remotePaths) {
    if (remotePaths.empty() || !hooks_.allowed()) return;
    std::vector<std::string> kinds[2];
    for (const auto& p : remotePaths) kinds[isSharedPath(p) ? 1 : 0].push_back(p);
    for (const auto& paths : kinds) {
        if (paths.empty()) continue;
        {
            std::lock_guard lock(mutex_);
            ++expectedPulls_;
        }
        sendJson({{"op", "pull"}, {"paths", paths}});
    }
}

void TransferManager::list(uint32_t request, const std::string& path) {
    Json entries = Json::array();
    Json reply = {{"op", "ls_r"}, {"req", request}, {"path", path}, {"parent", ""}};
    const bool full = hooks_.fullAccess();
    fs::path share = hooks_.sharedRoot();
    if (!share.empty() && !hooks_.shareable(share)) share.clear();
    // without access to everything, the top level is the shared folder
    const bool inShare = isSharedPath(path) || (!full && path.empty());
    if (!hooks_.allowed() || (inShare && share.empty()) || (!inShare && !full)) {
        reply["failed"] = true;
        reply["entries"] = entries;
        return sendJson(reply);
    }
    auto add = [&](const std::string& name, const fs::path& p, bool dir, uint64_t size) {
        entries.push_back({{"n", name}, {"p", pathUtf8(p)}, {"d", dir}, {"s", size}});
    };
    if (path.empty() && !inShare) {
        if (!share.empty()) add("Shared folder", fs::path(std::string(kShareScheme)), true, 0);
        for (const GUID* id : {&FOLDERID_Desktop, &FOLDERID_Documents, &FOLDERID_Downloads, &FOLDERID_Pictures}) {
            const fs::path p = knownFolder(*id);
            if (p.empty()) continue;
            // the name Explorer shows, e.g. "Documenti" for the Documents folder
            SHFILEINFOW info{};
            const bool named = SHGetFileInfoW(p.c_str(), 0, &info, sizeof info, SHGFI_DISPLAYNAME) != 0;
            add(named ? narrow(info.szDisplayName) : pathUtf8(p.filename()), p, true, 0);
        }
        wchar_t drives[512];
        const DWORD n = GetLogicalDriveStringsW(511, drives);
        for (const wchar_t* d = drives; n && n < 511 && *d; d += wcslen(d) + 1) add(narrow(d), d, true, 0);
    } else {
        const std::string asked = path.empty() ? std::string(kShareScheme) : path;
        fs::path dir;
        if (inShare) {
            if (const auto resolved = resolveShared(share, asked)) dir = *resolved;
            reply["path"] = asked;
            reply["top"] = !full && asked.size() == kShareScheme.size();
        } else {
            dir = utf8Path(path);
        }
        std::error_code ec;
        if (dir.empty() || (!inShare && !onLocalDrive(dir)) || !fs::is_directory(dir, ec)) {
            reply["failed"] = true;
        } else {
            if (inShare) {
                const size_t slash = asked.find_last_of('/');
                if (asked.size() > kShareScheme.size())
                    reply["parent"] = slash == std::string::npos ? std::string(kShareScheme) : asked.substr(0, slash);
            } else if (dir != dir.root_path()) {
                reply["parent"] = pathUtf8(dir.parent_path());
            }
            struct Item {
                std::wstring name;
                bool dir;
                uint64_t size;
            };
            std::vector<Item> items;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((dir / L"*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) {
                reply["failed"] = true;
            } else {
                do {
                    const std::wstring name = fd.cFileName;
                    if (name == L"." || name == L".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM)) continue;
                    // links could point out of the shared folder: they are not offered
                    if (inShare && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                        IsReparseTagNameSurrogate(fd.dwReserved0))
                        continue;
                    items.push_back({name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                                     (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow});
                } while (items.size() < 20000 && FindNextFileW(h, &fd));
                FindClose(h);
            }
            std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
                if (a.dir != b.dir) return a.dir;
                return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
            });
            if (items.size() > kMaxListing) {
                items.resize(kMaxListing);
                reply["truncated"] = true;
            }
            for (const auto& i : items) {
                if (!inShare) {
                    add(narrow(i.name), dir / i.name, i.dir, i.size);
                    continue;
                }
                const std::string below = asked.size() > kShareScheme.size() ? asked + "/" : asked;
                entries.push_back(
                    {{"n", narrow(i.name)}, {"p", below + narrow(i.name)}, {"d", i.dir}, {"s", i.size}});
            }
        }
    }
    reply["entries"] = std::move(entries);
    sendJson(reply);
}

}  // namespace fd::files
