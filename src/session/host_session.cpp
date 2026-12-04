#include "session/host_session.h"

#include <algorithm>

#include "audio/apps.h"
#include "core/json.h"
#include "core/log.h"
#include "files/share.h"
#include "input/keyboard.h"
#include "version.h"
#ifdef _WIN32
#include "video/encoder.h"
#endif

namespace fd {
namespace {
// Until the owner has answered, the other side only introduces itself and waits: a few
// small messages. More than this is somebody trying to fill the memory of this computer.
constexpr size_t kMaxEarlyBytes = 16 * 1024;
constexpr unsigned kMaxEarlyMessages = 400;
}  // namespace

HostSession::HostSession(SessionServices& services, const std::string& peerId, Bytes peerKey,
                         const std::string& sessionId)
    : SessionBase(services, peerId, sessionId), peerKey_(std::move(peerKey)) {
    stateSince_ = steadyMs();
}

HostSession::~HostSession() = default;

Permissions HostSession::effectivePermissions() const {
    // lock free: used from network, file and clipboard threads
    return {true,
            inputAllowed_.load(),
            true,
            filesAllowed_.load(),
            clipboardAllowed_.load(),
            sharedAllowed_.load()};
}

HostSnapshot HostSession::snapshot() const {
    HostSnapshot s;
    std::shared_ptr<net::Peer> p = peer();
    std::lock_guard lock(mutex_);
    s.state = state_;
    s.peerId = peerId_;
    s.peerName = peerName_;
    s.sas = transcript_.sas;
    s.fingerprint = crypto::keyFingerprint(peerKey_);
    s.codeVerified = authenticated_;
    s.knownDevice = services_.config().findTrusted(base64Encode(peerKey_)).has_value();
    s.permissions = permissions_;
    s.activeSinceMs = activeSince_;
    s.approvalDeadlineMs = state_ == HostState::AwaitingApproval ? stateSince_ + kApprovalSeconds * 1000 : 0;
    s.interrupted = state_ == HostState::Active && (!p || !p->isOpen());
    if (video_) s.video = video_->stats();
    return s;
}

void HostSession::setState(HostState state) {
    {
        std::lock_guard lock(mutex_);
        state_ = state;
        stateSince_ = steadyMs();
    }
    services_.changed();
}

void HostSession::start(const Json& offer) {
    net::PeerOptions options = services_.peerOptions();
    options.offerer = false;
    options.sessionId = sessionId_;
    std::weak_ptr<HostSession> weak = self();
    Executor* ex = &services_.executor();
    net::Peer::Callbacks cb;
    cb.signal = [weak, ex](const Json& body) {
        ex->post([weak, body] {
            if (auto s = weak.lock())
                if (s->state_ != HostState::Ended) s->services_.sendSignal(s->peerId_, body);
        });
    };
    cb.open = [weak, ex] {
        ex->post([weak] {
            auto s = weak.lock();
            if (!s || s->state_ != HostState::Negotiating) return;
            s->lastReceived_ = steadyMs();
            s->setState(HostState::Authenticating);
        });
    };
    cb.lost = [weak, ex](const std::string& why) {
        ex->post([weak, why] {
            auto s = weak.lock();
            if (!s || s->state_ == HostState::Ended) return;
            FD_INFO("incoming connection lost: {}", why);
            s->end("lost", false);
        });
    };
    cb.message = [weak, ex](net::Chan channel, rtc::message_variant&& data) {
        auto s = weak.lock();
        if (!s) return;
        s->lastReceived_ = steadyMs();
        if (channel == net::Chan::Control) {
            if (auto text = std::get_if<std::string>(&data)) {
                if (!s->admitted_ && (text->size() > kMaxEarlyBytes || ++s->early_ > kMaxEarlyMessages)) {
                    if (!s->flooded_.exchange(true))
                        ex->post([weak] {
                            if (auto s = weak.lock()) {
                                FD_WARN("too much data before the session was accepted");
                                s->end("protocol", true);
                            }
                        });
                    return;
                }
                ex->post([weak, text = std::move(*text)] {
                    auto s = weak.lock();
                    if (!s || s->state_ == HostState::Ended) return;
                    Json j = parseJson(text);
                    if (!j.is_object()) return;
                    try {
                        s->onControl(j);
                    } catch (const std::exception& e) {
                        FD_WARN("bad message from viewer: {}", e.what());
                    }
                });
            }
        } else if (auto bin = std::get_if<rtc::binary>(&data)) {
            auto bytes = reinterpret_cast<const uint8_t*>(bin->data());
            if (channel == net::Chan::Input || channel == net::Chan::Motion) {
                s->onInput(bytes, bin->size(), channel == net::Chan::Motion);
            } else if (channel == net::Chan::File) {
                // the manager exists only after the owner accepted the session
                if (auto files = s->transfers()) files->handleMessage(bytes, bin->size());
            }
        }
    };
    try {
        auto p = net::Peer::create(options, std::move(cb));
        setPeer(p);
        p->handleSignal(offer);
    } catch (const std::exception& e) {
        FD_ERROR("cannot answer connection: {}", e.what());
        end("error", false);
        return;
    }
    tick();
}

void HostSession::handleSignal(const Json& body) {
    if (body.value("k", "") == "bye") {
        end("remote", true);  // the viewer cancelled or closed deliberately
        return;
    }
    if (auto p = peer()) p->handleSignal(body);
}

void HostSession::tick() {
    std::weak_ptr<HostSession> weak = self();
    services_.executor().postDelayed(1000, [weak] {
        auto s = weak.lock();
        if (!s || s->state_ == HostState::Ended) return;
        const uint64_t idle = steadyMs() - s->stateSince_;
        if (s->state_ == HostState::Negotiating && idle > 30000) return s->end("timeout", false);
        if (s->state_ == HostState::Authenticating && idle > 20000) return s->end("timeout", false);
        if (s->state_ == HostState::AwaitingApproval && idle > kApprovalSeconds * 1000) return s->fail("timeout");
        if (s->state_ == HostState::Active) s->reportLayout(), s->reportApps();
#ifndef _WIN32
        if (s->state_ == HostState::Active) s->reportTimings();
#endif
        if (s->state_ == HostState::AwaitingApproval || s->state_ == HostState::Active) {
            if (s->video_) s->video_->reportSlowPing(s->pingExtraMs());
            s->heartbeat();
            if (steadyMs() - s->lastReceived_ > 12000) return s->end("lost", false);
        }
        s->services_.changed();
        s->tick();
    });
}

void HostSession::fail(const char* reason) {
    send({{"t", "rejected"}, {"reason", reason}});
    // give the message a moment to leave before tearing the connection down
    std::weak_ptr<HostSession> weak = self();
    failing_ = true;  // nothing else from this viewer is processed
    setState(HostState::Authenticating);
    services_.executor().postDelayed(300, [weak, r = std::string(reason)] {
        if (auto s = weak.lock()) s->end(r, true);
    });
}

void HostSession::onControl(const Json& m) {
    const std::string type = m.value("t", "");
    if (type == "bye") return end("remote", m.value("final", true));
    if (failing_) return;
    if (state_ == HostState::Authenticating) {
        if (type == "hello") onHello(m);
        else if (type == "reveal") onReveal(m);
        else if (type == "pake2") onPake(m);
        return;
    }
    if (state_ == HostState::AwaitingApproval) {
        if (type == "ping" || type == "pong") handleCommon(type, m);
        return;
    }
    if (state_ != HostState::Active) return;
    if (handleCommon(type, m)) return;
    if (type == "settings") {
        applyStreamSettings(m);
        if (video_) video_->update(stream_);
        applyPermissions();
    } else if (type == "keyframe") {
        if (video_) video_->requestKeyFrame();
    } else if (type == "loss") {
        if (video_) video_->reportLoss();
    } else if (type == "vack") {
        if (video_ && m.contains("f") && m["f"].is_number_unsigned()) {
            confirmed_ = m["f"].get<uint32_t>();
            video_->acknowledged(confirmed_);
        }
    } else if (type == "mixer") {
        watchApps_ = m.value("watch", false);
        appsSent_.clear();
        reportApps();
    } else if (type == "mix") {
        applyMix(m);
    }
}

void HostSession::onHello(const Json& m) {
    if (!commit_.empty()) return;
    if (m.value("v", 0) != FD_PROTOCOL_VERSION) return fail("version");
    auto commit = base64Decode(m.value("commit", ""));
    if (!commit || commit->size() != 32) return fail("protocol");
    {
        std::lock_guard lock(mutex_);
        peerName_ = cleanName(m.value("name", ""), 64);
    }
    commit_ = *commit;
    nonce_ = crypto::randomBytes(32);
    const Settings settings = services_.config().settings();
    send({{"t", "hello_ack"},
          {"v", FD_PROTOCOL_VERSION},
          {"name", settings.deviceName},
          {"nonce", base64Encode(nonce_)},
          {"password", settings.unattendedEnabled && !settings.unattendedSecret.empty()}});
}

void HostSession::onReveal(const Json& m) {
    if (commit_.empty() || !transcript_.sas.empty()) return;
    auto theirs = base64Decode(m.value("nonce", ""));
    auto p = peer();
    if (!theirs || theirs->size() != 32 || !p) return fail("protocol");
    // The viewer committed to its nonce before seeing ours, so neither side can steer the
    // verification code.
    const auto commitment = crypto::sha256(theirs->data(), theirs->size());
    if (!crypto::constantTimeEqual(commitment.data(), commit_.data(), 32)) return fail("protocol");
    const std::string local = p->localFingerprint(), remote = p->remoteFingerprint();
    if (local.empty() || remote.empty()) return fail("protocol");
    {
        std::lock_guard lock(mutex_);
        transcript_ = makeTranscript(services_.identity()->publicKey(), peerKey_, local, remote, nonce_, *theirs);
    }
    if (m.contains("settings") && m["settings"].is_object()) applyStreamSettings(m["settings"]);

    const std::string method = m.value("method", "ask");
    if (method == "code" || method == "password") {
        method_ = method == "code" ? AuthMethod::Code : AuthMethod::Password;
        const std::string secret =
            method_ == AuthMethod::Code ? services_.temporaryCode() : services_.unattendedSecret();
        if (secret.empty()) return fail(method_ == AuthMethod::Code ? "badcode" : "nopassword");
        if (!services_.beginAuthAttempt()) return fail("locked");
        attemptOpen_ = true;
        pake_ = std::make_unique<crypto::Jpake>(false, secret);
        auto r1 = base64Decode(m.value("r1", ""));
        if (!r1 || !pake_->readRoundOne(*r1)) return fail("protocol");
        const Bytes mine1 = pake_->writeRoundOne();
        const Bytes mine2 = pake_->writeRoundTwo();
        if (mine1.empty() || mine2.empty()) return fail("protocol");
        send({{"t", "pake"}, {"r1", base64Encode(mine1)}, {"r2", base64Encode(mine2)}});
        return;
    }
    if (method == "resume") {
        auto grant = services_.findResume(peerKey_);
        if (grant && crypto::sameSecret(m.value("mac", ""), confirmationMac(grant->token, "resume", transcript_))) {
            method_ = AuthMethod::Resume;
            authenticated_ = true;
        }
    }
    decide();
}

void HostSession::onPake(const Json& m) {
    if (!pake_ || authenticated_) return;
    auto r2 = base64Decode(m.value("r2", ""));
    Bytes key;
    if (r2 && pake_->readRoundTwo(*r2)) key = pake_->deriveSecret();
    const bool ok =
        !key.empty() && crypto::sameSecret(m.value("confirm", ""), confirmationMac(key, "viewer", transcript_));
    pake_.reset();
    attemptOpen_ = false;
    services_.endAuthAttempt(ok, method_);
    if (!ok) {
        FD_WARN("failed password authentication from {}", peerId_);
        return fail(method_ == AuthMethod::Code ? "badcode" : "badpassword");
    }
    authenticated_ = true;
    send({{"t", "pake_ok"}, {"confirm", confirmationMac(key, "host", transcript_)}});
    decide();
}

void HostSession::decide() {
    const Settings settings = services_.config().settings();
    const std::string key = base64Encode(peerKey_);
    if (method_ == AuthMethod::Resume && authenticated_) {
        auto grant = services_.findResume(peerKey_);
        if (grant) return accept(grant->permissions);
    }
    // Devices the owner explicitly authorised (their signature was verified during setup).
    if (settings.unattendedEnabled) {
        if (auto trusted = services_.config().findTrusted(key)) {
            services_.config().touchTrusted(key);
            return accept(trusted->permissions);
        }
        if (method_ == AuthMethod::Password && authenticated_) return accept(settings.unattendedPermissions);
    }
    if (method_ == AuthMethod::Code && authenticated_ && settings.codeSkipsApproval)
        return accept(settings.defaultPermissions);
    send({{"t", "waiting"}});
    setState(HostState::AwaitingApproval);
}

void HostSession::approve(const Permissions& permissions, bool allowUnattended) {
    std::weak_ptr<HostSession> weak = self();
    services_.executor().post([weak, permissions, allowUnattended] {
        auto s = weak.lock();
        if (!s || s->state_ != HostState::AwaitingApproval) return;
        if (allowUnattended) {
            TrustedEntry t;
            t.publicKey = base64Encode(s->peerKey_);
            t.id = s->peerId_;
            t.name = s->peerName_;
            t.permissions = permissions;
            t.added = t.lastSeen = unixSeconds();
            // Switched off, unattended access meant that nobody gets in alone. Switching it on
            // for this device does not bring the earlier password and devices back with it.
            if (!s->services_.config().settings().unattendedEnabled) {
                for (const auto& earlier : s->services_.config().trusted()) {
                    s->services_.config().revoke(earlier.publicKey);
                    if (auto raw = base64Decode(earlier.publicKey)) s->services_.revokeResume(*raw);
                }
                s->services_.config().update([](Settings& c) { c.unattendedSecret.clear(); });
            }
            s->services_.config().trust(t);
            s->services_.config().update([](Settings& c) { c.unattendedEnabled = true; });
        }
        s->accept(permissions);
    });
}

void HostSession::reject() {
    std::weak_ptr<HostSession> weak = self();
    services_.executor().post([weak] {
        auto s = weak.lock();
        if (s && s->state_ == HostState::AwaitingApproval) s->fail("declined");
    });
}

void HostSession::accept(const Permissions& permissions) {
    {
        std::lock_guard lock(mutex_);
        permissions_ = permissions;
        activeSince_ = steadyMs();
    }
    admitted_ = true;
    trackRemoteControl(permissions.control);
    inputAllowed_ = permissions.control;
    filesAllowed_ = permissions.files;
    clipboardAllowed_ = permissions.clipboard;
    sharedAllowed_ = permissions.shared;
    // a reconnection goes on in the same session folder
    if (method_ == AuthMethod::Resume)
        if (auto previous = services_.findResume(peerKey_); previous && !previous->folder.empty()) {
            std::lock_guard lock(mutex_);
            folder_ = previous->folder;
        }
    ResumeGrant grant{crypto::randomBytes(32), permissions, folderName()};
    services_.grantResume(peerKey_, grant);
    startServices(true);
    bool hevc = false;  // only where a GPU encoder for it exists: not in the software encoder of Linux
#ifdef _WIN32
    try {
        hevc = !video::listHardwareEncoders(video::createDevice(), Codec::Hevc).empty();
    } catch (const std::exception&) {
    }
#endif
    send({{"t", "accepted"},
          {"perms", announced(permissions).toJson()},
          {"token", base64Encode(grant.token)},
          {"name", services_.config().settings().deviceName},
          {"hevc", hevc},
          {"motion", true},
          {"vack", true},
          {"mixer", audio::appCaptureSupported()},
          {"layout", layout_ = input::foregroundLayout()}});
    setState(HostState::Active);
    applyPermissions();
    FD_INFO("remote session started with {}", peerId_);
}

std::string HostSession::peerLabel() const {
    std::lock_guard lock(mutex_);
    return peerName_;
}

// The other side's shared folder is this session's own folder, nothing else.
fs::path HostSession::sharedRoot() const {
    if (!sharedAllowed_) return {};
    const fs::path base = services_.config().sharedFolder();
    const auto folder = base.empty() ? std::nullopt : safeJoin(base, folderName());
    return folder ? *folder : fs::path();
}

// What the viewer is told: the shared folder only counts if it can be used. This also
// creates the session folder, so that the owner can put files in it straight away.
Permissions HostSession::announced(Permissions p) const {
    p.shared = p.shared && prepareShare(sharedRoot());
    return p;
}

// While the viewer has the mixer open: the applications that can be heard here. Their names
// are told only to whoever may listen.
void HostSession::reportApps() {
    if (!watchApps_ || state_ != HostState::Active || !permissions_.audio || !audio::appCaptureSupported()) return;
    Json list = Json::array();
    for (const auto& app : audio::listApps()) {
        if (list.size() >= 64) break;
        list.push_back({{"id", app.id}, {"name", app.name}, {"active", app.active}});
    }
    std::string text = list.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (text == appsSent_) return;
    appsSent_ = std::move(text);
    send({{"t", "apps"}, {"list", std::move(list)}});
}

void HostSession::applyMix(const Json& m) {
    if (!m.contains("apps") || !m["apps"].is_array()) return;
    mix_.clear();
    for (const Json& a : m["apps"]) {
        if (mix_.size() >= 64) break;
        if (!a.is_object()) continue;
        const std::string id = a.value("id", "");
        if (id.empty() || id.size() > 260) continue;
        AppVolume v;
        v.volume = std::clamp(a.value("volume", 1.0f), 0.0f, 1.0f);
        v.muted = a.value("muted", false);
        mix_[id] = v.gain();
    }
    if (audio_) audio_->setMix(mix_);
}

std::optional<POINT> HostSession::viewerPointer() const {
    if (!inputAllowed_) return std::nullopt;
    std::lock_guard lock(mutex_);
    return state_ == HostState::Active ? viewerAt_ : std::nullopt;
}

bool HostSession::controlling() const {
    if (!inputAllowed_) return false;
    std::lock_guard lock(mutex_);
    return state_ == HostState::Active;
}

// Thirty times a second: lets go of the viewer's buttons as the owner takes the mouse, and
// tells the viewer where the owner's pointer is.
void HostSession::watchOwner() {
    if (watchingOwner_) return;
    watchingOwner_ = true;
    ownerSent_.clear();  // tell the viewer anew
    watchOwnerAgain();
}

void HostSession::watchOwnerAgain() {
    std::weak_ptr<HostSession> weak = self();
    services_.executor().postDelayed(33, [weak] {
        auto s = weak.lock();
        if (!s) return;
        if (s->state_ != HostState::Active || !s->permissions_.control) {
            s->watchingOwner_ = false;
            return;
        }
        s->reportOwner();
        s->watchOwnerAgain();
    });
}

void HostSession::reportOwner() {
    const bool active = input::ownerMouse().active(steadyMs());
    if (active && !ownerWasActive_) {
        std::lock_guard lock(inputGate_);
        injector_.releaseButtons();
    }
    ownerWasActive_ = active;
    const auto at = input::ownerMouse().position();
    RECT monitor{};
    {
        std::lock_guard lock(mutex_);
        monitor = shown_;
    }
    if (!at || monitor.right <= monitor.left) return;
    const Json message = {{"t", "owner"},
                          {"active", active},
                          {"x", at->x - monitor.left},
                          {"y", at->y - monitor.top}};
    std::string text = message.dump();
    if (text == ownerSent_) return;
    ownerSent_ = std::move(text);
    send(message);
}

#ifndef _WIN32
// What this computer spends on a picture, for the viewer to see where the delay comes from; and in
// the log, for whoever is asked to send it.
void HostSession::reportTimings() {
    video::PipelineStats v;
    {
        std::lock_guard lock(mutex_);
        if (!video_) return;
        v = video_->stats();
    }
    if (v.captureMs < 0) return;
    send({{"t", "timings"}, {"capture", v.captureMs}, {"colour", v.colourMs}, {"encode", v.encodeMs}});
    if (++timingsSeen_ % 5 == 0)
        FD_INFO("sending {}x{}: capture {:.1f} ms, colours {:.1f} ms, encoding {:.1f} ms, {:.0f} pictures per second, target {} kbit/s",
                v.width, v.height, v.captureMs, v.colourMs, v.encodeMs, v.sentFps, v.targetKbps);
}
#endif

// Tells the viewer when the keyboard layout in use here changes.
void HostSession::reportLayout() {
    const uint32_t now = input::foregroundLayout();
    if (!now || now == layout_) return;
    layout_ = now;
    send({{"t", "layout"}, {"id", now}});
}

void HostSession::applyStreamSettings(const Json& s) {
    stream_.quality = static_cast<Quality>(std::clamp(s.value("quality", 0), 0, 3));
    const int h = s.value("maxHeight", 0);
    stream_.maxHeight = h <= 0 ? 0 : std::clamp(h, 360, 4320);
    stream_.fps = normalizedFps(s.value("fps", 60));
    stream_.codec = s.value("codec", 0) == 1 ? Codec::Hevc : Codec::H264;
    stream_.monitor = std::clamp(s.value("monitor", stream_.monitor), 0, 63);
    wantAudio_ = s.value("audio", wantAudio_);
    wantClipboard_ = s.value("clipboard", wantClipboard_);
}

void HostSession::startVideo() {
    video::HostPipeline::Callbacks cb;
    cb.frame = [this](const video::EncodedFrame& f, int width, int height, Codec codec, uint64_t captureUs) {
        auto p = peer();
        if (!p || f.data.size() > kMaxFrameBytes) return 0u;
        VideoChunkHeader h{};
        h.magic = 'V';
        h.flags = f.keyFrame ? kVideoKeyFrame : 0;
        h.codec = static_cast<uint8_t>(codec);
        h.frameId = ++frameId_;
        h.frameBytes = static_cast<uint32_t>(f.data.size());
        h.chunks = static_cast<uint16_t>((f.data.size() + kVideoChunkPayload - 1) / kVideoChunkPayload);
        h.captureUs = captureUs;
        h.width = static_cast<uint16_t>(width);
        h.height = static_cast<uint16_t>(height);
        for (uint16_t i = 0; i < h.chunks; ++i) {
            h.chunk = i;
            const size_t offset = static_cast<size_t>(i) * kVideoChunkPayload;
            p->sendBinary(net::Chan::Video, &h, sizeof h, f.data.data() + offset,
                          std::min(kVideoChunkPayload, f.data.size() - offset));
        }
        return h.frameId;
    };
    cb.cursor = [this](const video::CursorState& c, bool shape) {
        Json m = {{"t", "cursor"}, {"visible", c.visible}, {"x", c.x}, {"y", c.y}};
        if (shape && !c.pixels.empty()) {
            m["w"] = c.width;
            m["h"] = c.height;
            m["hx"] = c.hotX;
            m["hy"] = c.hotY;
            m["pixels"] = base64Encode(c.pixels);
        }
        send(m);
    };
    cb.backlog = [this]() -> size_t {
        auto p = peer();
        return p ? p->buffered(net::Chan::Video) : 0;
    };
    cb.monitors = [this](const std::vector<video::MonitorInfo>& monitors, int current) {
        Json list = Json::array();
        for (const auto& m : monitors)
            list.push_back({{"name", m.name}, {"w", m.width()}, {"h", m.height()}, {"primary", m.primary}});
        if (current >= 0 && current < static_cast<int>(monitors.size())) {
            injector_.setMonitor(monitors[current].rect);
            std::lock_guard lock(mutex_);
            shown_ = monitors[current].rect;
        }
        send({{"t", "monitors"}, {"list", list}, {"current", current}});
    };
    cb.error = [this](const std::string&) { send({{"t", "video_error"}}); };
    auto pipeline = std::make_unique<video::HostPipeline>(stream_, std::move(cb));
    std::lock_guard lock(mutex_);
    video_ = std::move(pipeline);
}

void HostSession::stopVideo() {
    std::unique_ptr<video::HostPipeline> old;
    {
        std::lock_guard lock(mutex_);
        old = std::move(video_);
    }
    // joining the video thread happens outside the lock
}

// Releases keys and buttons held by the viewer; no input can slip in afterwards.
void HostSession::releaseInput() {
    std::lock_guard lock(inputGate_);
    injector_.releaseAll();
}

// Marks the time during which the viewer may use mouse and keyboard, so that FeliDesk's
// own windows keep security settings and permissions for the person at this computer.
void HostSession::trackRemoteControl(bool controlled) {
    std::unique_ptr<input::RemoteControlScope> ended;
    {
        std::lock_guard lock(inputGate_);
        if (controlled && !control_) {
            viewerUsed_ = 0;
            control_ = std::make_unique<input::RemoteControlScope>();
        } else if (!controlled)
            ended = std::move(control_);
    }
    // its thread ends here, outside the lock that input delivery takes
}

void HostSession::applyPermissions() {
    const Permissions p = permissions_;
    trackRemoteControl(p.control);  // before any input is let through
    inputAllowed_ = p.control;
    filesAllowed_ = p.files;
    clipboardAllowed_ = p.clipboard;
    sharedAllowed_ = p.shared;
    if (p.view && !video_) startVideo();
    if (!p.view && video_) stopVideo();
    if (p.audio && wantAudio_ && !audio_) {
        audio_ = std::make_unique<audio::AudioSender>([this](const Bytes& packet) {
            if (auto peer = this->peer()) peer->sendBinary(net::Chan::Audio, packet.data(), packet.size());
        });
        audio_->setMix(mix_);
    }
    if ((!p.audio || !wantAudio_) && audio_) audio_.reset();
    if (!p.control) releaseInput();
    if (p.control) watchOwner();
    setClipboardSync(p.clipboard && wantClipboard_);
    if (!p.files && !p.shared)
        if (auto files = transfers()) files->abortAll("denied");
}

void HostSession::setPermissions(const Permissions& permissions) {
    std::weak_ptr<HostSession> weak = self();
    services_.executor().post([weak, permissions] {
        auto s = weak.lock();
        if (!s || s->state_ != HostState::Active) return;
        {
            std::lock_guard lock(s->mutex_);
            s->permissions_ = permissions;
        }
        if (auto grant = s->services_.findResume(s->peerKey_)) {
            grant->permissions = permissions;
            s->services_.grantResume(s->peerKey_, *grant);
        }
        s->applyPermissions();
        s->send({{"t", "perms"}, {"perms", s->announced(permissions).toJson()}});
        s->services_.changed();
    });
}

void HostSession::onInput(const uint8_t* data, size_t size, bool motion) {
    if (size != sizeof(InputEvent)) return;
    std::lock_guard gate(inputGate_);
    if (!inputAllowed_) return;
    // a sane upper bound protects the desktop from input floods
    const uint64_t now = steadyMs();
    if (now - inputWindow_ >= 1000) {
        inputWindow_ = now;
        inputCount_ = 0;
    }
    InputEvent e;
    memcpy(&e, data, sizeof e);
    if (++inputCount_ > 2000 && e.type == static_cast<uint8_t>(InputType::MouseMove)) return;
#ifndef _WIN32
    if (!motion && (e.type == static_cast<uint8_t>(InputType::MouseButton) ||
                    e.type == static_cast<uint8_t>(InputType::ReleaseAll))) {
        buttonEventAt_ = now;
        freeMoves_ = 0;
    }
#endif
    if (motion) {
        // only pointer movements, newest wins, and never in the middle of a drag
        if (e.type != static_cast<uint8_t>(InputType::MouseMove)) return;
#ifdef _WIN32
        if (injector_.buttonsHeld()) return;
#else
        if (injector_.buttonsHeld()) {
            // The viewer sends movements this way only while it holds no button. One that arrives out of its
            // turn is nothing; if they keep coming long after the latest button, its release has not made it.
            if (!freeMoves_++) freeSince_ = now;
            if (freeMoves_ < 5 || now - freeSince_ < 500 || now - buttonEventAt_ < 1000) return;
            FD_WARN("input: a button was still held here while the viewer holds none; let go");
            injector_.releaseButtons();
        }
        freeMoves_ = 0;
#endif
        const uint16_t sequence = static_cast<uint16_t>(e.data);
        if (motionSeen_ && static_cast<int16_t>(sequence - motionSequence_) <= 0) return;
        motionSeen_ = true;
        motionSequence_ = sequence;
    }
    // where the viewer points, for the owner to see
    const auto type = static_cast<InputType>(e.type);
    if (type == InputType::MouseMove ||
        ((type == InputType::MouseButton || type == InputType::Wheel) && (e.flags & kInputHasPosition))) {
        std::lock_guard lock(mutex_);
        if (shown_.right > shown_.left)
            viewerAt_ = POINT{shown_.left + MulDiv(e.x, shown_.right - shown_.left - 1, 65535),
                              shown_.top + MulDiv(e.y, shown_.bottom - shown_.top - 1, 65535)};
    }
    // the owner has the mouse until it has rested for a while
    const bool owners = input::ownerMouse().active(now);
    if (owners && input::yieldToOwner(e)) return;
    if (!owners && (type == InputType::MouseMove || type == InputType::MouseButton || type == InputType::Wheel))
        viewerUsed_ = now;
    injector_.apply(e);
}

void HostSession::disconnect() {
    inputAllowed_ = false;  // stop input immediately, before the executor gets to it
    filesAllowed_ = false;
    sharedAllowed_ = false;
    clipboardAllowed_ = false;
    std::weak_ptr<HostSession> weak = self();
    services_.executor().post([weak] {
        if (auto s = weak.lock()) {
            if (s->state_ == HostState::AwaitingApproval) return s->fail("declined");
            s->end("local", true);
        }
    });
}

void HostSession::end(const std::string& reason, bool revoke) {
    if (state_ == HostState::Ended) return;
    const bool wasActive = activeSince_ != 0;
    const bool lockDue = locks();
    inputAllowed_ = false;
    filesAllowed_ = false;
    sharedAllowed_ = false;
    clipboardAllowed_ = false;
    if (reason == "local") send({{"t", "bye"}, {"reason", "closed"}});
    if (attemptOpen_) {
        attemptOpen_ = false;
        services_.endAuthAttempt(false, method_);
    }
    audio_.reset();
    {
        std::lock_guard lock(mutex_);
        state_ = HostState::Ended;
    }
    stopVideo();
    releaseInput();
    trackRemoteControl(false);
    stopServices();
    if (auto p = peer()) {
        std::weak_ptr<net::Peer> wp = p;
        // let the goodbye message flush, then close
        services_.executor().postDelayed(reason == "local" ? 250 : 0, [wp] {
            if (auto peer = wp.lock()) peer->close();
        });
        services_.retire(p);
    }
    if (revoke)
        services_.revokeResume(peerKey_);
    else if (wasActive)
        services_.expireResumeLater(peerKey_);
    if (wasActive) FD_INFO("remote session with {} ended ({})", peerId_, reason);
    // a session that is replaced hands the lock on to the one that replaces it
    if (lockDue && reason != "replaced" && services_.config().settings().lockAfterSession) services_.lockComputer();
    services_.changed();
    services_.sessionEnded(shared_from_this());
}

}  // namespace fd
