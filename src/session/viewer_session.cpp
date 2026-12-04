#include "session/viewer_session.h"

#include <algorithm>

#include "core/json.h"
#include "core/log.h"
#include "version.h"
#ifdef _WIN32
#include "video/decoder.h"
#endif

namespace fd {

namespace {
constexpr uint64_t kConnectTimeoutMs = 30000;
constexpr uint64_t kReconnectWindowMs = 120000;
}  // namespace

ViewerSession::ViewerSession(SessionServices& services, ConnectRequest request, const std::string& sessionId)
    : SessionBase(services, request.id, sessionId), request_(std::move(request)) {
    const Settings s = services_.config().settings();
    preferences_.quality = s.quality;
    preferences_.maxHeight = s.maxHeight;
    preferences_.fps = s.fps;
    preferences_.hevc = s.preferHevc;
    preferences_.audio = s.playAudio;
    if (const auto saved = services_.config().audioChoices(peerId_)) {
        audioChoices_ = *saved;
        preferences_.audio = !saved->muted;
    }
    preferences_.clipboard = s.syncClipboard;
    receiver_ = std::make_unique<video::VideoReceiver>(
        [this] { send({{"t", "keyframe"}}); }, [this] { send({{"t", "loss"}}); },
        [this](uint32_t frame, uint64_t) {
            if (hostAcks_) send({{"t", "vack"}, {"f", frame}});
        });
    stateSince_ = steadyMs();
}

ViewerSession::~ViewerSession() {
    // stop the decoder thread before the rest of the object disappears
    receiver_.reset();
}

Permissions ViewerSession::effectivePermissions() const {
    std::lock_guard lock(mutex_);
    Permissions p = granted_;
    if (state_ != ViewerState::Active) p = {false, false, false, false, false, false};
    return p;
}

std::string ViewerSession::peerLabel() const {
    std::lock_guard lock(mutex_);
    return peerName_;
}

ViewerSnapshot ViewerSession::snapshot() const {
    std::lock_guard lock(mutex_);
    ViewerSnapshot s;
    s.state = state_;
    s.endReason = endReason_;
    s.peerId = peerId_;
    s.peerName = peerName_;
    s.sas = transcript_.sas;
    if (!peerKey_.empty()) s.fingerprint = crypto::keyFingerprint(peerKey_);
    s.permissions = granted_;
    s.viewOnly = request_.viewOnly;
    s.hostSupportsHevc = hevcHost_;
    s.volume = audioChoices_.volume;
    s.mixerSupported = mixerHost_;
    s.apps = apps_;
    for (auto& app : s.apps)
        if (auto it = audioChoices_.apps.find(app.id); it != audioChoices_.apps.end()) app.choice = it->second;
    s.videoError = videoError_;
    s.monitors = monitors_;
    s.preferences = preferences_;
    s.activeSinceMs = activeSince_;
    return s;
}

video::CursorState ViewerSession::cursor() const {
    std::lock_guard lock(mutex_);
    return cursor_;
}

void ViewerSession::setCursorListener(std::function<void()> listener) {
    std::lock_guard lock(mutex_);
    cursorListener_ = std::move(listener);
}

void ViewerSession::setState(ViewerState state) {
    {
        std::lock_guard lock(mutex_);
        state_ = state;
        stateSince_ = steadyMs();
    }
    services_.changed();
}

void ViewerSession::start() {
    openPeer();
    tick();
}

void ViewerSession::openPeer() {
    const uint64_t epoch = ++epoch_;
    transcript_ = state_ == ViewerState::Reconnecting ? transcript_ : Transcript{};
    pake_.reset();
    pakeKey_.clear();
    pakeVerified_ = false;
    introduced_ = false;
    net::PeerOptions options = services_.peerOptions();
    options.offerer = true;
    sessionId_ = hexEncode(crypto::randomBytes(12).data(), 12);
    options.sessionId = sessionId_;

    std::weak_ptr<ViewerSession> weak = self();
    Executor* ex = &services_.executor();
    net::Peer::Callbacks cb;
    auto current = [weak, epoch]() -> std::shared_ptr<ViewerSession> {
        auto s = weak.lock();
        if (!s || s->epoch_ != epoch) return nullptr;
        return s;
    };
    const bool resume = !token_.empty();
    cb.signal = [current, ex, resume](const Json& body) {
        ex->post([current, body, resume] {
            auto s = current();
            if (!s || s->state_ == ViewerState::Ended) return;
            Json b = body;
            if (resume && b.value("k", "") == "offer") b["resume"] = true;
            s->services_.sendSignal(s->peerId_, b);
        });
    };
    cb.open = [current, ex] {
        ex->post([current] {
            if (auto s = current()) s->onOpen();
        });
    };
    cb.lost = [current, ex](const std::string& why) {
        ex->post([current, why] {
            if (auto s = current()) s->connectionLost(why);
        });
    };
    cb.message = [current, ex](net::Chan channel, rtc::message_variant&& data) {
        auto s = current();
        if (!s) return;
        s->lastReceived_ = steadyMs();
        if (channel == net::Chan::Control) {
            if (auto text = std::get_if<std::string>(&data)) {
                ex->post([current, text = std::move(*text)] {
                    auto s = current();
                    if (!s || s->state_ == ViewerState::Ended) return;
                    Json j = parseJson(text);
                    if (!j.is_object()) return;
                    try {
                        s->onControl(j);
                    } catch (const std::exception& e) {
                        FD_WARN("bad message from host: {}", e.what());
                    }
                });
            }
        } else if (auto bin = std::get_if<rtc::binary>(&data)) {
            auto bytes = reinterpret_cast<const uint8_t*>(bin->data());
            if (channel == net::Chan::Video) {
                s->receiver_->push(bytes, bin->size());
            } else if (channel == net::Chan::Audio) {
                std::shared_ptr<audio::AudioPlayer> player;
                {
                    std::lock_guard lock(s->mutex_);
                    player = s->player_;
                }
                if (player) player->push(bytes, bin->size());
            } else if (channel == net::Chan::File) {
                if (auto files = s->transfers()) files->handleMessage(bytes, bin->size());
            }
        }
    };
    try {
        auto p = net::Peer::create(options, std::move(cb));
        setPeer(p);
        p->startOffer();
    } catch (const std::exception& e) {
        FD_ERROR("cannot create connection: {}", e.what());
        end("error");
    }
}

void ViewerSession::handleSignal(const Bytes& publicKey, const Json& body) {
    if (state_ == ViewerState::Ended) return;
    if (body.value("k", "") == "bye") {
        const std::string reason = body.value("reason", "declined");
        if (state_ == ViewerState::Reconnecting && reason == "busy") return;
        return end(reason);
    }
    if (peerKey_.empty()) {
        // First reply: the key must match the one remembered for this ID.
        auto known = services_.config().device(peerId_);
        if (known && !known->publicKey.empty() && known->publicKey != base64Encode(publicKey))
            return end("keymismatch");
        std::lock_guard lock(mutex_);
        peerKey_ = publicKey;
    } else if (peerKey_ != publicKey) {
        return end("keymismatch");
    }
    if (auto p = peer()) p->handleSignal(body);
}

void ViewerSession::undeliverable() {
    if (state_ == ViewerState::Connecting) end("offline");
}

void ViewerSession::onOpen() {
    if (state_ != ViewerState::Connecting && state_ != ViewerState::Reconnecting) return;
    if (peerKey_.empty()) return end("protocol");
    lastReceived_ = steadyMs();
    if (state_ == ViewerState::Connecting) setState(ViewerState::Authenticating);
    nonce_ = crypto::randomBytes(32);
    const auto commit = crypto::sha256(nonce_.data(), nonce_.size());
    send({{"t", "hello"},
          {"v", FD_PROTOCOL_VERSION},
          {"name", services_.config().settings().deviceName},
          {"commit", base64Encode(commit.data(), commit.size())}});
}

Json ViewerSession::settingsJson() const {
    std::lock_guard lock(mutex_);
    const bool hevc = preferences_.hevc && hevcHost_;
    return {{"quality", static_cast<int>(preferences_.quality)},
            {"maxHeight", preferences_.maxHeight},
            {"fps", preferences_.fps},
            {"codec", hevc ? 1 : 0},
            {"monitor", preferences_.monitor},
            {"audio", preferences_.audio},
            {"clipboard", preferences_.clipboard}};
}

void ViewerSession::onHelloAck(const Json& m) {
    if (m.value("v", 0) != FD_PROTOCOL_VERSION) return end("version");
    auto hostNonce = base64Decode(m.value("nonce", ""));
    auto p = peer();
    if (!hostNonce || hostNonce->size() != 32 || nonce_.empty() || !p) return end("protocol");
    const std::string local = p->localFingerprint(), remote = p->remoteFingerprint();
    if (local.empty() || remote.empty()) return end("protocol");
    {
        std::lock_guard lock(mutex_);
        peerName_ = cleanName(m.value("name", ""), 64);
        transcript_ = makeTranscript(peerKey_, services_.identity()->publicKey(), remote, local, *hostNonce, nonce_);
    }
    Json reveal = {{"t", "reveal"}, {"nonce", base64Encode(nonce_)}, {"settings", settingsJson()}};
    revealed_ = reveal["settings"].dump();
    if (!token_.empty()) {
        used_ = AuthMethod::Resume;
        reveal["method"] = "resume";
        reveal["mac"] = confirmationMac(token_, "resume", transcript_);
    } else if (request_.method == AuthMethod::Code || request_.method == AuthMethod::Password) {
        used_ = request_.method;
        std::string secret;
        if (used_ == AuthMethod::Code) {
            secret = normalizeCode(request_.secret);
        } else {
            if (!m.value("password", false)) return end("nopassword");
            secret = deriveUnattendedSecret(request_.secret, peerKey_);
        }
        pake_ = std::make_unique<crypto::Jpake>(true, secret);
        const Bytes r1 = pake_->writeRoundOne();
        if (r1.empty()) return end("badcode");
        reveal["method"] = used_ == AuthMethod::Code ? "code" : "password";
        reveal["r1"] = base64Encode(r1);
    } else {
        used_ = AuthMethod::Ask;
        reveal["method"] = "ask";
    }
    introduced_ = true;
    send(reveal);
    services_.changed();
}

void ViewerSession::onControl(const Json& m) {
    const std::string type = m.value("t", "");
    if (type == "bye") return end("closed");
    if (type == "rejected") return end(m.value("reason", "declined"));
    if (state_ == ViewerState::Authenticating || state_ == ViewerState::WaitingApproval ||
        state_ == ViewerState::Reconnecting) {
        if (type == "hello_ack") {
            if (!nonce_.empty()) {
                onHelloAck(m);
                nonce_.clear();
            }
        } else if (type == "pake" && pake_ && pakeKey_.empty()) {
            auto r1 = base64Decode(m.value("r1", ""));
            auto r2 = base64Decode(m.value("r2", ""));
            if (!r1 || !r2 || !pake_->readRoundOne(*r1) || !pake_->readRoundTwo(*r2)) return end("protocol");
            const Bytes mine = pake_->writeRoundTwo();
            pakeKey_ = pake_->deriveSecret();
            if (mine.empty() || pakeKey_.empty()) return end("protocol");
            send({{"t", "pake2"},
                  {"r2", base64Encode(mine)},
                  {"confirm", confirmationMac(pakeKey_, "viewer", transcript_)}});
        } else if (type == "pake_ok" && !pakeKey_.empty()) {
            // The host proves it knows the password too: no one sits in the middle.
            if (!crypto::sameSecret(m.value("confirm", ""), confirmationMac(pakeKey_, "host", transcript_)))
                return end("mitm");
            pakeVerified_ = true;
        } else if (type == "waiting") {
            if (state_ != ViewerState::Reconnecting) setState(ViewerState::WaitingApproval);
        } else if (type == "accepted") {
            // Before the introduction nothing says which proof is owed: refusing here is what
            // makes the check below hold.
            if (!introduced_) return end("protocol");
            // A host that skipped password verification must not be trusted with the session.
            if ((used_ == AuthMethod::Code || used_ == AuthMethod::Password) && !pakeVerified_) return end("mitm");
            onAccepted(m);
        } else if (type == "ping" || type == "pong") {
            handleCommon(type, m);
        }
        return;
    }
    if (state_ != ViewerState::Active) return;
    if (handleCommon(type, m)) return;
    if (type == "cursor") {
        onCursor(m);
    } else if (type == "owner") {
        std::function<void()> listener;
        {
            std::lock_guard lock(mutex_);
            owner_ = {true, m.value("active", false), std::clamp(m.value("x", 0), -100000, 100000),
                      std::clamp(m.value("y", 0), -100000, 100000), owner_.serial + 1};
            listener = cursorListener_;
        }
        if (listener) listener();  // only the picture needs drawing again
    } else if (type == "monitors") {
        {
            std::lock_guard lock(mutex_);
            monitors_.clear();
            for (const Json& e : m.value("list", Json::array())) {
                if (monitors_.size() >= 32) break;
                monitors_.push_back(
                    {cleanName(e.value("name", ""), 64), e.value("w", 0), e.value("h", 0), e.value("primary", false)});
            }
            // a number outside the list would be read past its end by whoever draws
            const int last = std::max(static_cast<int>(monitors_.size()) - 1, 0);
            preferences_.monitor = std::clamp(m.value("current", 0), 0, last);
        }
        services_.changed();
    } else if (type == "perms") {
        {
            std::lock_guard lock(mutex_);
            granted_ = Permissions::fromJson(m.value("perms", Json::object()));
        }
        applyLocalServices();
        services_.changed();
    } else if (type == "apps") {
        std::vector<RemoteApp> apps;
        if (m.contains("list") && m["list"].is_array())
            for (const Json& e : m["list"]) {
                if (apps.size() >= 64) break;
                if (!e.is_object()) continue;
                RemoteApp app{e.value("id", ""), cleanName(e.value("name", ""), 80), e.value("active", false), {}};
                if (!app.id.empty() && app.id.size() <= 260) apps.push_back(std::move(app));
            }
        {
            std::lock_guard lock(mutex_);
            apps_ = std::move(apps);
        }
        services_.changed();
    } else if (type == "layout") {
        hostLayout_ = m.value("id", 0u);
        services_.changed();
#ifndef _WIN32
    } else if (type == "timings") {
        // what a computer on Linux measures of its own part of the delay
        receiver_->hostTimings(std::clamp(m.value("capture", -1.0), -1.0, 60000.0), std::clamp(m.value("colour", -1.0), -1.0, 60000.0),
                               std::clamp(m.value("encode", -1.0), -1.0, 60000.0));
#endif
    } else if (type == "video_error") {
        {
            std::lock_guard lock(mutex_);
            videoError_ = true;
        }
        services_.changed();
    }
}

void ViewerSession::onAccepted(const Json& m) {
    auto token = base64Decode(m.value("token", ""));
    const bool reconnect = state_ == ViewerState::Reconnecting;
    {
        std::lock_guard lock(mutex_);
        granted_ = Permissions::fromJson(m.value("perms", Json::object()));
        peerName_ = cleanName(m.value("name", peerName_), 64);
        // offer HEVC only when the host can encode it and this PC can decode it
#ifdef _WIN32
        hevcHost_ = m.value("hevc", false) && video::VideoDecoder::supports(Codec::Hevc);
#else
        hevcHost_ = false;  // this side decodes H.264 only
#endif
        if (token && token->size() == 32) token_ = *token;
        hostMotion_ = m.value("motion", false);
        hostAcks_ = m.value("vack", false);
        mixerHost_ = m.value("mixer", false);
        apps_.clear();
        owner_ = {};
        hostLayout_ = m.value("layout", 0u);
        videoError_ = false;
        if (!reconnect) activeSince_ = steadyMs();
    }
    receiver_->reset();
    attempt_ = 0;
    buttonsHeld_ = 0;
    request_.secret.clear();  // not needed any more; reconnections use the token
    setState(ViewerState::Active);
    startServices(false);
    applyLocalServices();
    Json chosen = settingsJson();
    // The host has these since the introduction. Told again, it may start its video over, with a
    // second large key frame right behind the first; only a change made meanwhile is told.
    if (chosen.dump() != revealed_) {
        chosen["t"] = "settings";
        send(chosen);
    }
    sendMix();
    if (watchingApps_ && mixerHost_) send({{"t", "mixer"}, {"watch", true}});
    services_.config().recordConnection(peerId_, peerName_, base64Encode(peerKey_));
    services_.changed();
}

void ViewerSession::applyLocalServices() {
    Permissions p;
    StreamPreferences prefs;
    {
        std::lock_guard lock(mutex_);
        p = granted_;
        prefs = preferences_;
    }
    std::shared_ptr<audio::AudioPlayer> old;
    {
        std::lock_guard lock(mutex_);
        if (p.audio && prefs.audio) {
            if (!player_) player_ = std::make_shared<audio::AudioPlayer>();
            player_->setGain(audioChoices_.volume * audioChoices_.volume);
        } else {
            old = std::move(player_);
        }
    }
    if (old) services_.retire(old);
    setClipboardSync(p.clipboard && prefs.clipboard);
}

OwnerPointer ViewerSession::owner() const {
    std::lock_guard lock(mutex_);
    return owner_;
}

void ViewerSession::onCursor(const Json& m) {
    std::function<void()> listener;
    {
        std::lock_guard lock(mutex_);
        cursor_.visible = m.value("visible", false);
        cursor_.x = m.value("x", 0);
        cursor_.y = m.value("y", 0);
        if (m.contains("pixels")) {
            const int w = m.value("w", 0), h = m.value("h", 0);
            auto pixels = base64Decode(m.value("pixels", ""));
            if (pixels && w > 0 && h > 0 && w <= 256 && h <= 256 &&
                pixels->size() == static_cast<size_t>(w) * h * 4) {
                cursor_.width = w;
                cursor_.height = h;
                cursor_.hotX = std::clamp(m.value("hx", 0), 0, w - 1);
                cursor_.hotY = std::clamp(m.value("hy", 0), 0, h - 1);
                cursor_.pixels = std::move(*pixels);
                ++cursor_.shapeSerial;
            }
        }
        listener = cursorListener_;
    }
    if (listener) listener();
}

void ViewerSession::setPreferences(const StreamPreferences& preferences) {
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().post([weak, preferences] {
        auto s = weak.lock();
        if (!s) return;
        {
            std::lock_guard lock(s->mutex_);
            s->preferences_ = preferences;
        }
        if (s->state_ == ViewerState::Active) {
            s->applyLocalServices();
            Json j = s->settingsJson();
            j["t"] = "settings";
            s->send(j);
        }
        s->services_.changed();
    });
}

void ViewerSession::setVolume(float volume) {
    {
        std::lock_guard lock(mutex_);
        audioChoices_.volume = std::clamp(volume, 0.0f, 1.0f);
        if (player_) player_->setGain(audioChoices_.volume * audioChoices_.volume);
    }
    services_.changed();
}

void ViewerSession::setAppVolume(const std::string& id, const AppVolume& volume) {
    {
        std::lock_guard lock(mutex_);
        AppVolume v = volume;
        v.volume = std::clamp(v.volume, 0.0f, 1.0f);
        if (v.isDefault())
            audioChoices_.apps.erase(id);
        else if (audioChoices_.apps.size() < 64 || audioChoices_.apps.count(id))
            audioChoices_.apps[id] = v;
    }
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().post([weak] {
        if (auto s = weak.lock(); s && s->state_ == ViewerState::Active) s->sendMix();
    });
    services_.changed();
}

void ViewerSession::sendMix() {
    Json apps = Json::array();
    {
        std::lock_guard lock(mutex_);
        if (!mixerHost_) return;
        for (const auto& [id, v] : audioChoices_.apps)
            apps.push_back({{"id", id}, {"volume", v.volume}, {"muted", v.muted}});
    }
    send({{"t", "mix"}, {"apps", std::move(apps)}});
}

void ViewerSession::watchApps(bool watch) {
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().post([weak, watch] {
        auto s = weak.lock();
        if (!s) return;
        s->watchingApps_ = watch;
        if (s->state_ == ViewerState::Active && s->mixerHost_) s->send({{"t", "mixer"}, {"watch", watch}});
    });
}

void ViewerSession::saveAudioChoices() {
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().post([weak] {
        auto s = weak.lock();
        if (!s) return;
        AudioChoices choices;
        {
            std::lock_guard lock(s->mutex_);
            s->audioChoices_.muted = !s->preferences_.audio;
            choices = s->audioChoices_;
        }
        s->services_.config().setAudioChoices(s->peerId_, std::move(choices));
    });
}

void ViewerSession::setViewOnly(bool viewOnly) {
    if (viewOnly) {
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::ReleaseAll);
        sendInput(e);
    }
    {
        std::lock_guard lock(mutex_);
        request_.viewOnly = viewOnly;
    }
    services_.changed();
}

bool ViewerSession::canControl() const {
    std::lock_guard lock(mutex_);
    return state_ == ViewerState::Active && granted_.control && !request_.viewOnly;
}

void ViewerSession::sendInput(const InputEvent& event) {
    if (!canControl()) return;
    auto p = peer();
    if (!p) return;
    InputEvent e = event;
    const auto type = static_cast<InputType>(e.type);
    if (type == InputType::MouseButton && e.data >= 0 && e.data <= 4) {
        if (e.flags & kInputDown)
            buttonsHeld_ |= 1u << e.data;
        else
            buttonsHeld_ &= ~(1u << e.data);
    } else if (type == InputType::ReleaseAll) {
        buttonsHeld_ = 0;
    } else if (type == InputType::MouseMove && hostMotion_ && !buttonsHeld_) {
        e.data = static_cast<int16_t>(++motionSequence_);
        p->sendBinary(net::Chan::Motion, &e, sizeof e);
        return;
    }
    p->sendBinary(net::Chan::Input, &e, sizeof e);
}

void ViewerSession::connectionLost(const std::string& why) {
    if (state_ == ViewerState::Ended) return;
    FD_INFO("connection to {} lost: {}", peerId_, why);
    if (state_ == ViewerState::Active) {
        stopServices();
        reconnectStarted_ = steadyMs();
        attempt_ = 0;
        setState(ViewerState::Reconnecting);
        scheduleRetry();
    } else if (state_ == ViewerState::Reconnecting) {
        scheduleRetry();
    } else {
        end(why == "failed" ? "network" : "lost");
    }
}

void ViewerSession::scheduleRetry() {
    ++epoch_;  // ignore further events from the dead connection
    setPeer(nullptr);
    if (steadyMs() - reconnectStarted_ > kReconnectWindowMs) return end("lost");
    const unsigned delay = std::min(1000u << std::min(attempt_, 4u), 10000u);
    ++attempt_;
    std::weak_ptr<ViewerSession> weak = self();
    const uint64_t epoch = epoch_;
    services_.executor().postDelayed(delay, [weak, epoch] {
        auto s = weak.lock();
        if (!s || s->epoch_ != epoch || s->state_ != ViewerState::Reconnecting) return;
        s->stateSince_ = steadyMs();
        s->openPeer();
    });
}

void ViewerSession::tick() {
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().postDelayed(1000, [weak] {
        auto s = weak.lock();
        if (!s || s->state_ == ViewerState::Ended) return;
        const uint64_t now = steadyMs();
        const uint64_t inState = now - s->stateSince_;
        switch (s->state_) {
            case ViewerState::Connecting:
                if (inState > kConnectTimeoutMs) return s->end(s->peerKey_.empty() ? "noanswer" : "network");
                break;
            case ViewerState::Authenticating:
                if (inState > 20000) return s->end("noanswer");
                break;
            case ViewerState::WaitingApproval:
                s->heartbeat();
                if (inState > 75000) return s->end("timeout");
                break;
            case ViewerState::Active:
                s->heartbeat();
                if (now - s->lastReceived_ > 8000) s->connectionLost("silent");
                break;
            case ViewerState::Reconnecting:
                // an attempt that does not complete in time is abandoned
                if (s->peer() && inState > 15000) {
                    s->stateSince_ = now;
                    s->scheduleRetry();
                }
                if (now - s->reconnectStarted_ > kReconnectWindowMs) return s->end("lost");
                break;
            default:
                break;
        }
        s->services_.changed();
        s->tick();
    });
}

void ViewerSession::disconnect() {
    std::weak_ptr<ViewerSession> weak = self();
    services_.executor().post([weak] {
        if (auto s = weak.lock()) s->end("local");
    });
}

void ViewerSession::end(const std::string& reason) {
    if (state_ == ViewerState::Ended) return;
    if (reason == "local") {
        send({{"t", "bye"}, {"final", true}});
        // cancels a request that is still pending on the other side
        services_.sendSignal(peerId_, {{"k", "bye"}, {"sid", sessionId_}});
    }
    {
        std::lock_guard lock(mutex_);
        state_ = ViewerState::Ended;
        endReason_ = reason;
    }
    stopServices();
    std::shared_ptr<audio::AudioPlayer> player;
    {
        std::lock_guard lock(mutex_);
        player = std::move(player_);
        token_.clear();
    }
    player.reset();
    if (auto p = peer()) {
        std::weak_ptr<net::Peer> wp = p;
        services_.executor().postDelayed(reason == "local" ? 250 : 0, [wp] {
            if (auto peer = wp.lock()) peer->close();
        });
        services_.retire(p);
    }
    FD_INFO("viewer session with {} ended ({})", peerId_, reason);
    services_.changed();
}

}  // namespace fd
