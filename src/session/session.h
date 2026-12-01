// State shared by both ends of a remote session: the peer connection, chat, clipboard,
// file transfers, heartbeat and the authentication transcript.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/executor.h"
#include "crypto/crypto.h"
#include "files/transfer.h"
#include "input/clipboard.h"
#include "net/peer.h"

namespace fd {

class SessionBase;
class HostSession;

enum class AuthMethod { Ask, Code, Password, Resume };

struct ResumeGrant {
    Bytes token;
    Permissions permissions;
    std::string folder{};  // the session folder, kept across a reconnection
};

// Services the sessions need from the engine. Called on the executor unless noted.
class SessionServices {
public:
    virtual ~SessionServices() = default;
    virtual Executor& executor() = 0;
    virtual Config& config() = 0;
    virtual std::shared_ptr<crypto::Identity> identity() = 0;
    virtual void changed() = 0;  // any thread
    virtual bool sendSignal(const std::string& to, const Json& body) = 0;
    virtual net::PeerOptions peerOptions() = 0;
    // password authentication, rate limited
    virtual bool beginAuthAttempt() = 0;
    virtual void endAuthAttempt(bool success, AuthMethod method) = 0;
    virtual std::string temporaryCode() = 0;
    virtual std::string unattendedSecret() = 0;
    // automatic reconnection
    virtual void grantResume(const Bytes& publicKey, const ResumeGrant& grant) = 0;
    virtual std::optional<ResumeGrant> findResume(const Bytes& publicKey) = 0;
    virtual void revokeResume(const Bytes& publicKey) = 0;
    virtual void expireResumeLater(const Bytes& publicKey) = 0;
    virtual void sessionEnded(const std::shared_ptr<SessionBase>& session) = 0;
    virtual void lockComputer() = 0;
    // keeps an object alive until callbacks already running on other threads have returned
    virtual void retire(std::shared_ptr<void> object) = 0;
};

struct ChatMessage {
    bool mine = false;
    std::string text;  // the file name for an attachment
    int64_t time = 0;
    // attachments: the transfer that carries the file, while its manager exists
    uint32_t file = 0;
    uint64_t size = 0;
    std::weak_ptr<files::TransferManager> source{};
};

struct Transcript {
    crypto::Hash hash{};
    std::string sas;  // short code both users can compare, "123 456"
};
Transcript makeTranscript(const Bytes& hostKey, const Bytes& viewerKey, const std::string& hostFingerprint,
                          const std::string& viewerFingerprint, const Bytes& hostNonce, const Bytes& viewerNonce);
std::string confirmationMac(const Bytes& key, const char* role, const Transcript& transcript);
std::string deriveUnattendedSecret(const std::string& password, const Bytes& hostKey);
std::string normalizeCode(const std::string& code);

class SessionBase : public std::enable_shared_from_this<SessionBase> {
public:
    SessionBase(SessionServices& services, std::string peerId, std::string sessionId);
    virtual ~SessionBase();

    const std::string& peerId() const { return peerId_; }
    const std::string& sessionId() const { return sessionId_; }
    std::vector<ChatMessage> chat() const;
    void sendChat(const std::string& text);  // any thread
    // Sends a file as a chat message; false if it cannot be sent (folder, too large).
    bool sendChatFile(const fs::path& file);
    int unreadChat() const;
    void markChatRead();
    std::shared_ptr<files::TransferManager> transfers() const;
    // Every session has its own folder, "date time - name". What arrives goes there; on the
    // controlled computer it lies inside the shared folder when that permission is granted,
    // and then it is all the other side sees.
    // How the person on the other side is called here: the name given to their computer
    // on this one if there is one, else the name their computer gives itself.
    std::string remoteName() const;
    std::string folderName() const;
    fs::path localFolder() const;  // creates it
    net::PeerStats peerStats() const;
    int roundTripMs() const { return rtt_; }

protected:
    std::shared_ptr<net::Peer> peer() const;
    void setPeer(std::shared_ptr<net::Peer> peer);
    bool send(const Json& message);  // control channel, any thread
    bool handleCommon(const std::string& type, const Json& message);  // chat, ping, clipboard
    void startServices(bool host);   // transfers
    void setClipboardSync(bool enabled);
    void stopServices();
    void heartbeat();                // periodic ping
    // How much longer than at its best the latest ping takes, or the one still unanswered.
    int pingExtraMs() const;
    virtual Permissions effectivePermissions() const = 0;
    virtual std::string peerLabel() const = 0;
    // The session folder inside the shared one while that is granted (host), else empty.
    virtual fs::path sharedRoot() const { return {}; }
    // Creates the session folder in the shared one; false if that folder cannot be shared.
    bool prepareShare(const fs::path& folder) const;
    mutable std::string folder_;  // guarded by mutex_
    virtual void onPong(int64_t offsetUs, int rttMs) {}

    SessionServices& services_;
    const std::string peerId_;
    std::string sessionId_;
    mutable std::mutex mutex_;
    std::atomic<uint64_t> lastReceived_{0};
    std::atomic<int> rtt_{-1};

private:
    void addChat(ChatMessage message);
    std::shared_ptr<net::Peer> peer_;
    std::shared_ptr<files::TransferManager> files_;
    std::unique_ptr<input::ClipboardSync> clipboard_;
    std::vector<ChatMessage> chat_;
    int unread_ = 0;
    int bestRtt_ = 1 << 30;
    uint64_t bestRttAt_ = 0;
    std::atomic<uint64_t> unansweredUs_{0};  // when the oldest ping still waiting was sent
};

}  // namespace fd
