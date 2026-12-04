#include "session/session.h"

#include <cctype>
#include <ctime>

#include "core/log.h"
#include "files/share.h"

namespace fd {

Transcript makeTranscript(const Bytes& hostKey, const Bytes& viewerKey, const std::string& hostFp,
                          const std::string& viewerFp, const Bytes& hostNonce, const Bytes& viewerNonce) {
    Transcript t;
    crypto::Sha256 h;
    h.field("FeliDesk-auth-v1").field(hostKey).field(viewerKey).field(hostFp).field(viewerFp).field(hostNonce).field(
        viewerNonce);
    t.hash = h.finish();
    auto s = crypto::hmacSha256(t.hash.data(), t.hash.size(), "sas", 3);
    uint32_t v;
    memcpy(&v, s.data(), 4);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%03u %03u", (v % 1000000) / 1000, v % 1000);
    t.sas = buf;
    return t;
}

std::string confirmationMac(const Bytes& key, const char* role, const Transcript& t) {
    std::string data = role;
    data.append(reinterpret_cast<const char*>(t.hash.data()), t.hash.size());
    auto mac = crypto::hmacSha256(key, data);
    return base64Encode(mac.data(), mac.size());
}

std::string deriveUnattendedSecret(const std::string& password, const Bytes& hostKey) {
    static constexpr char label[] = "FeliDesk-unattended-v1";
    Bytes salt(label, label + sizeof label - 1);
    salt.insert(salt.end(), hostKey.begin(), hostKey.end());
    return base64Encode(crypto::pbkdf2Sha256(password, salt, 200000, 32));
}

std::string normalizeCode(const std::string& code) {
    std::string out;
    for (unsigned char c : code)
        if (std::isalnum(c)) out += static_cast<char>(std::toupper(c));
    return out;
}

SessionBase::SessionBase(SessionServices& services, std::string peerId, std::string sessionId)
    : services_(services), peerId_(std::move(peerId)), sessionId_(std::move(sessionId)) {}

SessionBase::~SessionBase() = default;

std::shared_ptr<net::Peer> SessionBase::peer() const {
    std::lock_guard lock(mutex_);
    return peer_;
}

void SessionBase::setPeer(std::shared_ptr<net::Peer> p) {
    std::shared_ptr<net::Peer> old;
    {
        std::lock_guard lock(mutex_);
        old = std::move(peer_);
        peer_ = std::move(p);
        bestRtt_ = 1 << 30;
        unansweredUs_ = 0;
    }
    if (old) {
        old->close();
        services_.retire(old);
    }
}

bool SessionBase::send(const Json& message) {
    auto p = peer();
    return p && p->sendText(net::Chan::Control, message.dump(-1, ' ', false, Json::error_handler_t::replace));
}

net::PeerStats SessionBase::peerStats() const {
    auto p = peer();
    return p ? p->stats() : net::PeerStats{};
}

std::vector<ChatMessage> SessionBase::chat() const {
    std::lock_guard lock(mutex_);
    return chat_;
}
int SessionBase::unreadChat() const {
    std::lock_guard lock(mutex_);
    return unread_;
}
void SessionBase::markChatRead() {
    std::lock_guard lock(mutex_);
    unread_ = 0;
}

void SessionBase::sendChat(const std::string& text) {
    if (text.empty() || text.size() > 4000) return;
    if (!send({{"t", "chat"}, {"text", text}})) return;
    {
        std::lock_guard lock(mutex_);
        chat_.push_back({true, text, unixSeconds()});
        if (chat_.size() > 500) chat_.erase(chat_.begin());
    }
    services_.changed();
}

void SessionBase::addChat(ChatMessage message) {
    {
        std::lock_guard lock(mutex_);
        if (!message.mine) ++unread_;
        chat_.push_back(std::move(message));
        if (chat_.size() > 500) chat_.erase(chat_.begin());
    }
    services_.changed();
}

bool SessionBase::sendChatFile(const fs::path& file) {
    auto manager = transfers();
    if (!manager) return false;
    const uint32_t id = manager->sendChatFile(file);
    if (!id) return false;
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    addChat({true, pathUtf8(file.filename()), unixSeconds(), id, ec ? 0 : size, manager});
    return true;
}

std::string SessionBase::remoteName() const {
    if (const auto device = services_.config().device(peerId_); device && !device->alias.empty())
        return device->alias;
    const std::string name = peerLabel();
    return name.empty() ? std::string("PC") : name;
}

std::string SessionBase::folderName() const {
    {
        std::lock_guard lock(mutex_);
        if (!folder_.empty()) return folder_;
    }
    std::wstring who;
    for (wchar_t c : widen(peerLabel()))
        if (c >= 32 && !wcschr(L"<>:\"/\\|?*", c) && who.size() < 40) who += c;
    while (!who.empty() && (who.back() == L'.' || who.back() == L' ')) who.pop_back();
    if (who.empty()) who = widen(peerId_);
    std::tm local{};
    const time_t now = static_cast<time_t>(unixSeconds());
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    wchar_t when[32];
    wcsftime(when, 32, L"%Y-%m-%d %H.%M.%S", &local);
    const std::string name = narrow(std::wstring(when) + L" - " + who);
    std::lock_guard lock(mutex_);
    if (folder_.empty()) folder_ = name;
    return folder_;
}

bool SessionBase::prepareShare(const fs::path& folder) const {
    Config& config = services_.config();
    const fs::path base = config.sharedFolder();
    if (base.empty() || folder.empty()) return false;
    std::error_code ec;
    fs::create_directories(base, ec);
    if (!files::shareableFolder(base, config.directory())) return false;
    fs::create_directories(folder, ec);
    return files::pathInside(folder, base);
}

fs::path SessionBase::localFolder() const {
    const fs::path shared = sharedRoot();
    if (!shared.empty() && prepareShare(shared)) return shared;
    const auto joined = safeJoin(services_.config().downloadDirectory(), folderName());
    const fs::path folder = joined ? *joined : services_.config().downloadDirectory();
    std::error_code ec;
    fs::create_directories(folder, ec);
    return folder;
}

std::shared_ptr<files::TransferManager> SessionBase::transfers() const {
    std::lock_guard lock(mutex_);
    return files_;
}

void SessionBase::startServices(bool host) {
    {
        std::lock_guard lock(mutex_);
        if (files_) return;
    }
    files::TransferManager::Hooks hooks;
    // A transfer thread can briefly outlive the session, hence the weak references.
    std::weak_ptr<SessionBase> weak = weak_from_this();
    hooks.send = [weak](const void* data, size_t size) {
        auto self = weak.lock();
        auto p = self ? self->peer() : nullptr;
        return p && p->sendBinary(net::Chan::File, data, size);
    };
    hooks.buffered = [weak]() -> size_t {
        auto self = weak.lock();
        auto p = self ? self->peer() : nullptr;
        return p ? p->buffered(net::Chan::File) : 0;
    };
    Config* config = &services_.config();
    hooks.downloadDir = [weak, config] {
        auto self = weak.lock();
        return self ? self->localFolder() : config->downloadDirectory();
    };
    hooks.allowed = [weak] {
        auto self = weak.lock();
        if (!self) return false;
        const Permissions p = self->effectivePermissions();
        return p.files || p.shared;
    };
    hooks.fullAccess = [weak] {
        auto self = weak.lock();
        return self && self->effectivePermissions().files;
    };
    hooks.sharedRoot = [weak]() -> fs::path {
        auto self = weak.lock();
        return self ? self->sharedRoot() : fs::path();
    };
    hooks.shareable = [weak](const fs::path& folder) {
        auto self = weak.lock();
        return self && self->prepareShare(folder);
    };
    hooks.changed = [weak] {
        if (auto self = weak.lock()) self->services_.changed();
    };
    // the manager that calls this is known only once it exists
    auto holder = std::make_shared<std::weak_ptr<files::TransferManager>>();
    hooks.chatFile = [weak, holder](uint32_t id, const std::string& name, uint64_t size) {
        if (auto self = weak.lock()) self->addChat({false, name, unixSeconds(), id, size, *holder});
    };
    auto manager = std::make_shared<files::TransferManager>(host, std::move(hooks));
    *holder = manager;
    std::lock_guard lock(mutex_);
    files_ = std::move(manager);
}

void SessionBase::setClipboardSync(bool enabled) {
    // called on the executor only
    if (!enabled) {
        clipboard_.reset();
        return;
    }
    if (clipboard_) return;
    clipboard_ = std::make_unique<input::ClipboardSync>([this](const input::ClipboardData& d) {
        if (!effectivePermissions().clipboard) return;
        Json m = {{"t", "clip"}};
        if (!d.text.empty()) m["text"] = d.text;
        if (!d.png.empty()) m["png"] = base64Encode(d.png);
        auto p = peer();
        if (!p) return;
        const std::string s = m.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (s.size() < p->maxMessageSize()) p->sendText(net::Chan::Control, s);
    });
}

void SessionBase::stopServices() {
    setClipboardSync(false);
    std::shared_ptr<files::TransferManager> manager;
    {
        std::lock_guard lock(mutex_);
        manager = std::move(files_);
    }
    if (manager) manager->abortAll("lost");
    // Network threads may still hold a reference; destruction happens later, off those threads.
    if (manager) services_.retire(manager);
}

void SessionBase::heartbeat() {
    const uint64_t now = steadyUs();
    uint64_t none = 0;
    unansweredUs_.compare_exchange_strong(none, now);
    send({{"t", "ping"}, {"t0", now}});
}

int SessionBase::pingExtraMs() const {
    int best;
    {
        std::lock_guard lock(mutex_);
        best = bestRtt_;
    }
    if (best == 1 << 30) return 0;
    const uint64_t since = unansweredUs_;
    const int waiting = since ? static_cast<int>((steadyUs() - since) / 1000) : 0;
    return std::max(0, std::max(rtt_.load(), waiting) - best);
}

bool SessionBase::handleCommon(const std::string& type, const Json& m) {
    if (type == "ping") {
        send({{"t", "pong"}, {"t0", m.value("t0", 0ull)}, {"th", steadyUs()}});
        return true;
    }
    if (type == "pong") {
        const uint64_t t0 = m.value("t0", 0ull), th = m.value("th", 0ull), now = steadyUs();
        if (t0 && now >= t0) {
            if (t0 >= unansweredUs_) unansweredUs_ = 0;
            const int rtt = static_cast<int>((now - t0) / 1000);
            rtt_ = rtt;
            // keep the offset measured with the lowest delay, refreshing it periodically
            if (rtt <= bestRtt_ || steadyMs() - bestRttAt_ > 30000) {
                bestRtt_ = rtt;
                bestRttAt_ = steadyMs();
                onPong(static_cast<int64_t>(th) - static_cast<int64_t>(t0 + (now - t0) / 2), rtt);
            }
        }
        return true;
    }
    if (type == "chat") {
        const std::string text = m.value("text", "");
        if (text.empty() || text.size() > 4000) return true;
        {
            std::lock_guard lock(mutex_);
            chat_.push_back({false, text, unixSeconds()});
            if (chat_.size() > 500) chat_.erase(chat_.begin());
            ++unread_;
        }
        services_.changed();
        return true;
    }
    if (type == "clip") {
        if (!effectivePermissions().clipboard || !clipboard_) return true;
        input::ClipboardData d;
        d.text = m.value("text", "");
        if (d.text.size() > input::kMaxClipboardText) d.text.clear();
        if (m.contains("png")) {
            auto png = base64Decode(m.value("png", ""));
            if (png && png->size() <= input::kMaxClipboardImage) d.png = std::move(*png);
        }
        if (!d.empty()) clipboard_->apply(std::move(d));
        return true;
    }
    return false;
}

}  // namespace fd
