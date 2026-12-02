// The application core, independent of any user interface: identity, rendezvous
// connection, optional embedded server and all remote sessions.
#pragma once
#include <deque>
#include <map>

#include "net/envelope.h"
#include "net/server.h"
#include "net/signaling.h"
#include "session/host_session.h"
#include "session/viewer_session.h"

namespace fd {

struct NetworkState {
    net::ServerStatus status = net::ServerStatus::NotConfigured;
    std::string error;  // "", "unreachable", "key", "idtaken", "rate"
    bool hosting = false;
    std::string hostingError;
    int hostedDevices = 0;
    bool relayRunning = false;
};

// Locks the screen of this computer (LockWorkStation on Windows, `loginctl lock-session` on Linux).
void lockThisComputer();

class Engine final : public SessionServices {
public:
    // Throws if the identity cannot be loaded.
    explicit Engine(const fs::path& dataDirectory);
    ~Engine() override;

    void start();
    void shutdown();
    // Called (from any thread) whenever something visible changed.
    void setListener(std::function<void()> listener);

    const std::string& myId() const { return identity_->id(); }
    std::string temporaryCode() override;
    void renewCode();
    NetworkState network() const;
    void applySettings();  // after network settings changed
    // Empty password removes unattended password access.
    void setUnattendedPassword(const std::string& password);
    std::vector<std::string> inviteLinks() const;  // while hosting the server

    // Returns nullptr with `error` set ("badid", "self", "offline") if it cannot start.
    std::shared_ptr<ViewerSession> connect(const ConnectRequest& request, std::string& error);
    std::shared_ptr<HostSession> hostSession() const;
    std::vector<std::shared_ptr<ViewerSession>> viewers() const;
    void forgetViewer(const std::shared_ptr<ViewerSession>& viewer);
    void disconnectIncoming();
    void disconnectAll();

    // SessionServices
    Executor& executor() override { return executor_; }
    Config& config() override { return *config_; }
    std::shared_ptr<crypto::Identity> identity() override { return identity_; }
    void changed() override;
    bool sendSignal(const std::string& to, const Json& body) override;
    net::PeerOptions peerOptions() override;
    bool beginAuthAttempt() override;
    void endAuthAttempt(bool success, AuthMethod method) override;
    std::string unattendedSecret() override;
    void grantResume(const Bytes& publicKey, const ResumeGrant& grant) override;
    std::optional<ResumeGrant> findResume(const Bytes& publicKey) override;
    void revokeResume(const Bytes& publicKey) override;
    void expireResumeLater(const Bytes& publicKey) override;
    void sessionEnded(const std::shared_ptr<SessionBase>& session) override;
    void retire(std::shared_ptr<void> object) override;
    void lockComputer() override { locker_(); }
    // Replaces what locking this computer does: the tests never lock it. Before start().
    void setLocker(std::function<void()> locker) { locker_ = std::move(locker); }

private:
    void configureNetwork();
    void onRelay(const std::string& from, const Json& envelope);
    void onOffer(const net::OpenedEnvelope& message);

    std::unique_ptr<Config> config_;
    std::shared_ptr<crypto::Identity> identity_;
    mutable std::mutex mutex_;
    std::function<void()> listener_;
    std::string code_;
    NetworkState network_;
    std::shared_ptr<HostSession> host_;
    std::vector<std::shared_ptr<ViewerSession>> viewers_;

    // executor-only state
    net::EnvelopeVerifier verifier_;
    std::unique_ptr<net::SignalingClient> signaling_;
    std::unique_ptr<net::RendezvousServer> server_;
    std::string serverFingerprint_;
    struct Resume {
        ResumeGrant grant;
        uint64_t expires = 0;  // 0 while the session is alive
        uint64_t serial = 0;
    };
    std::map<Bytes, Resume> resume_;
    std::deque<std::pair<std::string, uint64_t>> offers_;
    int authFailures_ = 0, codeFailures_ = 0, authPending_ = 0;
    uint64_t lockedUntil_ = 0, lastFailure_ = 0, resumeSerial_ = 0;
    bool stopped_ = false;
    std::function<void()> locker_ = [] { lockThisComputer(); };

    Executor executor_;  // destroyed first: its tasks use the members above
};

}  // namespace fd
