// The controlling side: connects to a remote ID, authenticates, receives video and audio,
// sends input and reconnects automatically if the network drops.
#pragma once
#include "audio/audio.h"
#include "session/session.h"
#include "video/types.h"
#include "video/receiver.h"

namespace fd {

enum class ViewerState { Connecting, Authenticating, WaitingApproval, Active, Reconnecting, Ended };

struct ConnectRequest {
    std::string id;
    AuthMethod method = AuthMethod::Ask;  // Ask, Code or Password
    std::string secret;
    bool viewOnly = false;
};

struct StreamPreferences {
    Quality quality = Quality::Auto;
    int maxHeight = 0;
    int fps = 60;
    bool hevc = false;
    int monitor = 0;
    bool audio = true;
    bool clipboard = true;
};

struct RemoteMonitor {
    std::string name;
    int width = 0, height = 0;
    bool primary = false;
};

// An application of the remote computer, with the volume chosen for it here.
struct RemoteApp {
    std::string id, name;
    bool active = false;
    AppVolume choice;
};

// The pointer of the person at the remote computer, as they left it.
struct OwnerPointer {
    bool known = false;
    bool active = false;  // they are using the mouse: ours is ignored there
    int x = 0, y = 0;     // pixels of the monitor being shown
    uint64_t serial = 0;  // changes with every news
};

struct ViewerSnapshot {
    ViewerState state = ViewerState::Connecting;
    std::string endReason;
    std::string peerId, peerName, sas, fingerprint;
    Permissions permissions{false, false, false, false, false};
    bool viewOnly = false;
    bool hostSupportsHevc = false;
    bool videoError = false;
    std::vector<RemoteMonitor> monitors;
    StreamPreferences preferences;
    float volume = 1.0f;            // how loud the remote audio is played here
    bool mixerSupported = false;    // the remote computer can adjust single applications
    std::vector<RemoteApp> apps;    // filled while the mixer is watched
    uint64_t activeSinceMs = 0;
};

class ViewerSession : public SessionBase {
public:
    ViewerSession(SessionServices& services, ConnectRequest request, const std::string& sessionId);
    ~ViewerSession() override;

    void start();  // executor
    void handleSignal(const Bytes& publicKey, const Json& body);  // executor
    void undeliverable();                                          // executor
    void disconnect();                                             // any thread
    void end(const std::string& reason);                           // executor

    ViewerSnapshot snapshot() const;
    video::CursorState cursor() const;
    OwnerPointer owner() const;
    video::VideoReceiver& receiver() { return *receiver_; }

    // any thread
    void setPreferences(const StreamPreferences& preferences);
    void setViewOnly(bool viewOnly);
    // Listening choices: they never change what is heard at the remote computer.
    void setVolume(float volume);
    void setAppVolume(const std::string& id, const AppVolume& volume);
    void watchApps(bool watch);  // while the mixer is on screen
    void saveAudioChoices();     // remembered for this computer
    bool canControl() const;
    void sendInput(const InputEvent& event);
#ifndef _WIN32
    void forgetHeldButtons() { buttonsHeld_ = 0; }  // for the checks: as if a release had been sent and lost
#endif
    // Layout in use on the remote computer; 0 if unknown (older versions never say).
    uint32_t hostLayout() const { return hostLayout_; }
    void requestKeyFrame() { send({{"t", "keyframe"}}); }

    // Set by the window showing this session; invoked on network threads.
    void setCursorListener(std::function<void()> listener);

protected:
    Permissions effectivePermissions() const override;
    std::string peerLabel() const override;
    void onPong(int64_t offsetUs, int rttMs) override { receiver_->setClockOffset(offsetUs); }

private:
    std::shared_ptr<ViewerSession> self() { return std::static_pointer_cast<ViewerSession>(shared_from_this()); }
    void openPeer();
    void onControl(const Json& message);
    void onOpen();
    void onHelloAck(const Json& message);
    void onAccepted(const Json& message);
    void onCursor(const Json& message);
    void connectionLost(const std::string& why);
    void scheduleRetry();
    void tick();
    void setState(ViewerState state);
    Json settingsJson() const;
    void applyLocalServices();
    void sendMix();

    ConnectRequest request_;
    std::unique_ptr<video::VideoReceiver> receiver_;
    std::shared_ptr<audio::AudioPlayer> player_;
    ViewerState state_ = ViewerState::Connecting;
    std::string endReason_, peerName_;
    Bytes peerKey_, nonce_, token_;
    std::string revealed_;  // the video settings the host was told in the introduction
    Transcript transcript_;
    std::unique_ptr<crypto::Jpake> pake_;
    Bytes pakeKey_;
    bool pakeVerified_ = false;
    bool introduced_ = false;  // this connection's hello has been answered
    AuthMethod used_ = AuthMethod::Ask;
    Permissions granted_{false, false, false, false, false};
    StreamPreferences preferences_;
    std::vector<RemoteMonitor> monitors_;
    bool hevcHost_ = false, videoError_ = false;
    AudioChoices audioChoices_;
    bool mixerHost_ = false, watchingApps_ = false;
    std::vector<RemoteApp> apps_;
    // input routing: see InputEvent in protocol.h
    std::atomic<bool> hostMotion_{false};
    std::atomic<bool> hostAcks_{false};  // the host paces its video on the frames confirmed
    std::atomic<uint32_t> hostLayout_{0};
    std::atomic<unsigned> buttonsHeld_{0};
    std::atomic<uint16_t> motionSequence_{0};
    uint64_t stateSince_ = 0, activeSince_ = 0, reconnectStarted_ = 0;
    unsigned attempt_ = 0;
    std::atomic<uint64_t> epoch_{0};
    video::CursorState cursor_;
    OwnerPointer owner_;
    std::function<void()> cursorListener_;
};

}  // namespace fd
