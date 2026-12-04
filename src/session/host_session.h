// The controlled side: authenticates the viewer, waits for the owner's decision, then
// streams screen and audio and applies input, strictly within the granted permissions.
#pragma once
#include "audio/audio.h"
#include "input/injector.h"
#include "input/remote_guard.h"
#include "session/session.h"
#include "video/host_pipeline.h"

namespace fd {

enum class HostState { Negotiating, Authenticating, AwaitingApproval, Active, Ended };

struct HostSnapshot {
    HostState state = HostState::Negotiating;
    std::string peerId, peerName, sas, fingerprint;
    bool codeVerified = false;
    bool knownDevice = false;
    Permissions permissions;
    uint64_t activeSinceMs = 0;
    uint64_t approvalDeadlineMs = 0;
    bool interrupted = false;  // connection lost, waiting for the viewer to come back
    video::PipelineStats video;
};

class HostSession : public SessionBase {
public:
    static constexpr unsigned kApprovalSeconds = 60;

    HostSession(SessionServices& services, const std::string& peerId, Bytes peerKey, const std::string& sessionId);
    ~HostSession() override;

    const Bytes& peerKey() const { return peerKey_; }
    void start(const Json& offer);                // executor
    void handleSignal(const Json& body);          // executor
    void approve(const Permissions& permissions, bool allowUnattended);  // any thread
    void reject();                                // any thread
    void setPermissions(const Permissions& permissions);                 // any thread
    void disconnect();                            // any thread: the owner ends the session
    void end(const std::string& reason, bool revoke);                    // executor
    HostSnapshot snapshot() const;
    // Where the viewer's mouse points on this desktop, whether or not it may move the
    // pointer right now. Nothing until it has moved, or without the control permission.
    std::optional<POINT> viewerPointer() const;
    bool controlling() const;  // an active session whose viewer may use mouse and keyboard
    // when the viewer's mouse last moved this computer's pointer, 0 if never
    uint64_t viewerUsedAt() const { return viewerUsed_; }
    uint32_t confirmedFrame() const { return confirmed_; }  // the latest the viewer says it has
    std::string ownName() const { return services_.config().settings().deviceName; }
    bool ended() const { return snapshot().state == HostState::Ended; }
    // Whether the computer is to be locked once this is over (executor).
    bool locks() const { return activeSince_ != 0 || lockOwed_; }
    void oweLock() { lockOwed_ = true; }  // it replaces a session that was owed one

protected:
    Permissions effectivePermissions() const override;

private:
    std::shared_ptr<HostSession> self() { return std::static_pointer_cast<HostSession>(shared_from_this()); }
    void onControl(const Json& message);
    void onInput(const uint8_t* data, size_t size, bool motion);
    void onHello(const Json& message);
    void onReveal(const Json& message);
    void onPake(const Json& message);
    void decide();
    void accept(const Permissions& permissions);
    void applyPermissions();
    void applyStreamSettings(const Json& settings);
    void startVideo();
    void stopVideo();
    void releaseInput();
    void tick();
    void setState(HostState state);
    void fail(const char* reason);

    const Bytes peerKey_;
    HostState state_ = HostState::Negotiating;
    std::string peerName_;
    Bytes commit_, nonce_;
    Transcript transcript_;
    AuthMethod method_ = AuthMethod::Ask;
    std::unique_ptr<crypto::Jpake> pake_;
    bool attemptOpen_ = false;
    bool authenticated_ = false;  // code, password or resume token proven
    bool failing_ = false;
    bool lockOwed_ = false;
    // read by the network thread: until accepted, little is listened to
    std::atomic<bool> admitted_{false};
    std::atomic<bool> flooded_{false};
    std::atomic<unsigned> early_{0};
    Permissions permissions_{false, false, false, false, false};
    uint64_t stateSince_ = 0;
    uint64_t activeSince_ = 0;
    video::StreamSettings stream_;
    bool wantAudio_ = true;
    bool wantClipboard_ = true;
    std::atomic<bool> inputAllowed_{false};
    std::atomic<bool> filesAllowed_{false};
    std::atomic<bool> clipboardAllowed_{false};
    std::atomic<bool> sharedAllowed_{false};
    std::unique_ptr<video::HostPipeline> video_;
    std::unique_ptr<audio::AudioSender> audio_;
    std::map<std::string, float> mix_;  // gain per application, as the viewer chose
    bool watchApps_ = false;            // the viewer has the mixer open
    std::string appsSent_;              // the last list told to the viewer
    input::InputInjector injector_;
    std::mutex inputGate_;
    std::vector<video::MonitorInfo> monitors_;
    uint32_t frameId_ = 0;
    uint64_t inputWindow_ = 0;
    int inputCount_ = 0;
    uint16_t motionSequence_ = 0;  // newest movement applied from the motion channel
    bool motionSeen_ = false;
#ifndef _WIN32
    // movements without a button that come while one is held here (guarded by inputGate_)
    uint64_t buttonEventAt_ = 0, freeSince_ = 0;
    int freeMoves_ = 0;
#endif
    // present while the viewer may use mouse and keyboard; guarded by inputGate_
    std::unique_ptr<input::RemoteControlScope> control_;
    void trackRemoteControl(bool controlled);
    Permissions announced(Permissions permissions) const;
    std::string peerLabel() const override;
    fs::path sharedRoot() const override;
    void reportLayout();
#ifndef _WIN32
    void reportTimings();
    unsigned timingsSeen_ = 0;
#endif
    void watchOwner();   // while the viewer may control
    void watchOwnerAgain();
    void reportOwner();
    bool watchingOwner_ = false, ownerWasActive_ = false;
    std::string ownerSent_;
    RECT shown_{};  // the monitor being shown; guarded by mutex_
    std::optional<POINT> viewerAt_;  // guarded by mutex_
    std::atomic<uint64_t> viewerUsed_{0};
    std::atomic<uint32_t> confirmed_{0};
    void reportApps();
    void applyMix(const Json& message);
    uint32_t layout_ = 0;  // keyboard layout last told to the viewer
};

}  // namespace fd
