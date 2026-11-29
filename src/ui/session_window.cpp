#include "ui/session_window.h"

#include <knownfolders.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <thread>

#include "core/image.h"
#include "core/log.h"
#include "input/injector.h"
#include "input/remote_guard.h"
#include "ui/app.h"
#include "ui/snap.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

namespace {
constexpr UINT kFrame = WM_APP + 20;
constexpr UINT kCursor = WM_APP + 21;
constexpr UINT kFullscreenKey = WM_APP + 22;
constexpr float kPanelWidth = 360;
constexpr float kBarHeight = 52, kBarStep = 42, kPillWidth = 96, kPillHeight = 28;
constexpr float kBarMargin = 10, kBarSnap = 28;
// where the toolbar was left, as a share of the free room: 0 and 1 are the edges, so a bar
// resting against one stays there when the window changes size
float gBarX = 0.5f, gBarY = 0.0f;
SessionWindow* gKeyboardTarget = nullptr;
}  // namespace

Bytes tintPointer(const Bytes& pixels, uint32_t rgb, float opacity) {
    Bytes out = pixels;
    const int colour[3] = {static_cast<int>(rgb & 255), static_cast<int>((rgb >> 8) & 255),
                           static_cast<int>((rgb >> 16) & 255)};  // blue, green, red
    for (size_t i = 0; i + 3 < out.size(); i += 4) {
        const int light = (pixels[i] * 114 + pixels[i + 1] * 587 + pixels[i + 2] * 299) / 1000;
        for (int c = 0; c < 3; ++c)
            out[i + c] = static_cast<uint8_t>((colour[c] * light + 255 * (255 - light)) / 255);
        out[i + 3] = static_cast<uint8_t>(pixels[i + 3] * opacity + 0.5f);
    }
    return out;
}

SessionWindow::SessionWindow(std::shared_ptr<ViewerSession> session) : session_(std::move(session)) {
    vsync_ = false;  // show frames as soon as they are decoded
}

SessionWindow::~SessionWindow() {
    detach();
    if (cursor_) DestroyIcon(cursor_);
}

void SessionWindow::open() {
    WindowOptions o;
    title_ = formatId(session_->peerId()) + L" — FeliDesk";
    o.title = title_;
    o.width = 1280;
    o.height = 800;
    o.minWidth = 720;
    o.minHeight = 480;
    create(o);
    physicalKeys_ = App::get().engine().config().settings().physicalKeys;
    DragAcceptFiles(hwnd_, TRUE);
    attachOutput();
    HWND h = hwnd_;
    session_->setCursorListener([h] { PostMessageW(h, kCursor, 0, 0); });
}

void SessionWindow::attachOutput() {
    GfxCore& core = GfxCore::get();
    deviceGeneration_ = core.generation();
    converter_.reset();
    HWND h = hwnd_;
    auto pending = framePending_;
    session_->receiver().setOutput(core.device(), [h, pending] {
        if (!pending->exchange(true)) PostMessageW(h, kFrame, 0, 0);
    });
}

void SessionWindow::detach() {
    if (detached_) return;
    detached_ = true;
    installKeyboardHook(false);
    session_->setCursorListener(nullptr);
    session_->receiver().clearOutput();
    converter_.reset();
}

void SessionWindow::refresh() {
    if (!hwnd_ || detached_) return;
    const auto s = session_->snapshot();
    std::wstring title = (s.peerName.empty() ? formatId(s.peerId) : widen(s.peerName)) + L" — FeliDesk";
    if (title != title_) {
        title_ = title;
        SetWindowTextW(hwnd_, title_.c_str());
    }
    if (s.state != ViewerState::Active) installKeyboardHook(false);
    else if (GetForegroundWindow() == hwnd_) installKeyboardHook(true);
    const int unread = session_->unreadChat();
    if (unread > seenUnread_ && GetForegroundWindow() != hwnd_) FlashWindow(hwnd_, TRUE);
    seenUnread_ = unread;
    invalidate();
}

void SessionWindow::onClose() {
    if (remoteInteraction()) {
        ui_.refuse();
        invalidate();
        return;
    }
    const auto session = session_;
    releaseRemoteInput();
    App::get().viewerClosed(session);  // destroys this window after the handler returns
}

bool SessionWindow::drawUnderlay(ID3D11Texture2D* back) {
    if (detached_) return false;
    GfxCore& core = GfxCore::get();
    if (deviceGeneration_ != core.generation()) attachOutput();
    const auto s = session_->snapshot();
    if (s.state != ViewerState::Active && s.state != ViewerState::Reconnecting) return false;
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    const float scale = dpiScale();
    const float panel = panel_ == Panel::None ? 0 : kPanelWidth;
    const float areaW = static_cast<float>(desc.Width) - panel * scale, areaH = static_cast<float>(desc.Height);
    bool drawn = false;
    session_->receiver().withFrame([&](ID3D11Texture2D* frame, int w, int h) {
        if (areaW < 16 || areaH < 16) return;
        const float k = std::min(areaW / w, areaH / h);
        const float vw = std::floor(w * k), vh = std::floor(h * k);
        const float vx = std::floor((areaW - vw) / 2), vy = std::floor((areaH - vh) / 2);
        RECT source{0, 0, w, h};
        RECT target{static_cast<LONG>(vx), static_cast<LONG>(vy), static_cast<LONG>(vx + vw),
                    static_cast<LONG>(vy + vh)};
        video_ = {vx / scale, vy / scale, vw / scale, vh / scale};
        remoteW_ = w;
        remoteH_ = h;
        if (!converter_) converter_ = std::make_unique<video::Converter>(core.device());
        const float bg[4] = {0.055f, 0.050f, 0.070f, 1};
        converter_->toRgb(frame, source, back, target, bg);
        drawn = true;
    });
    return drawn;
}

void SessionWindow::draw(Ui& ui) {
    const auto s = session_->snapshot();
    chrome_.clear();
    const bool live = s.state == ViewerState::Active || s.state == ViewerState::Reconnecting;
    if (!live || remoteW_ == 0) background(ui.c);

    moveToolbar(ui);
    if (s.state == ViewerState::Active) pointers(ui, s);

    if (live) {
        if (panel_ != Panel::None) sidePanel(ui);
        if (stats_) statsCard(ui, s);
    }
    if (s.state != ViewerState::Active) overlay(ui, s);
    if (s.state == ViewerState::Active) {
        popup(ui, s);
        toolbar(ui, s);
    }
    syncAudio(s, ui.in.down);
    if (s.videoError && s.state == ViewerState::Active) {
        const Rect r{video_.cx() - 230, clientRect().h - 60, 460, 38};
        ui.c.fill(r, Color(kDanger, 0.92f), 19);
        ui.c.text(tr(L"Il computer remoto non riesce a catturare lo schermo.",
                     L"The remote computer cannot capture its screen."),
                  r, {13, Weight::Medium, kText, Align::Center});
    }
    if (!toast_.empty() && steadyMs() < toastUntil_) {
        const float w = std::min(clientRect().w - 40, ui.c.textWidth(toast_, 13, Weight::Medium) + 40);
        const Rect r{(clientRect().w - w) / 2, clientRect().h - 62, w, 40};
        ui.c.fill(r, Color(kWhite, 0.96f), 20);
        ui.c.text(toast_, r.inset(14, 0), {13, Weight::Medium, Color(kInk), Align::Center});
        ui.animate();
    }
}

// The two pointers on the remote screen. Yours is the system pointer over the picture, in
// blue; the owner's is drawn in orange, with its name, where they left it.
void SessionWindow::pointers(Ui& ui, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    const bool controlling = session_->canControl();
    const video::CursorState cursor = session_->cursor();
    const OwnerPointer owner = session_->owner();
    const bool paused = controlling && owner.active;
    if (controlling && video_.contains(ui.in.x, ui.in.y))
        ui.setCursor(cursor.visible ? remoteCursor(cursor, paused) : nullptr);
    if (remoteW_ <= 0) return;
    int sourceW = remoteW_, sourceH = remoteH_;
    if (s.preferences.monitor < static_cast<int>(s.monitors.size())) {
        sourceW = s.monitors[s.preferences.monitor].width;
        sourceH = s.monitors[s.preferences.monitor].height;
    }
    if (sourceW <= 0 || sourceH <= 0) return;
    const float kx = video_.w / sourceW, ky = video_.h / sourceH;
    std::wstring ownerName = widen(session_->remoteName());
    if (ownerName.size() > 28) ownerName = ownerName.substr(0, 27) + L"…";
    auto tag = [&](float x, float y, float opacity) {
        const float w = c.textWidth(ownerName, 11.5f, Weight::SemiBold) + 18;
        const Rect r{std::min(x, video_.right() - w - 2), std::min(y, video_.bottom() - 22), w, 20};
        c.fill(r, Color(kOwnerPointer, opacity), 10);
        c.text(ownerName, r, {11.5f, Weight::SemiBold, Color(kInk, opacity), Align::Center});
    };
    auto inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < sourceW && y < sourceH; };
    if (!controlling) {
        // only watching: the pointer of the remote screen is the owner's
        if (cursor.visible && !cursor.pixels.empty() && inside(cursor.x, cursor.y)) {
            const Bytes tinted = tintPointer(cursor.pixels, kOwnerPointer);
            // never so small that it is lost in a reduced picture
            const float size = std::max(kx, 0.75f);
            const float x = video_.x + cursor.x * kx - cursor.hotX * size;
            const float y = video_.y + cursor.y * ky - cursor.hotY * size;
            c.bitmap(tinted.data(), cursor.width, cursor.height, {x, y, cursor.width * size, cursor.height * size});
            tag(video_.x + cursor.x * kx + 12, video_.y + cursor.y * ky + 18, 1.0f);
        }
        return;
    }
    if (!owner.known) return;  // an older version on the other side
    if (inside(owner.x, owner.y)) {
        const float x = video_.x + owner.x * kx, y = video_.y + owner.y * ky;
        const float opacity = owner.active ? 1.0f : 0.7f;
        const Rect arrow{x - 4.6f, y - 2.3f, 27, 27};  // the tip of the drawing lies on the spot
        c.path("M4 2 L4 19.5 L8.6 15.4 L11.6 22 L15 20.4 L12.1 14 L18.5 14 Z", arrow, Color(kOwnerPointer, opacity),
               1, true);
        c.path("M4 2 L4 19.5 L8.6 15.4 L11.6 22 L15 20.4 L12.1 14 L18.5 14 Z", arrow, Color(kWhite, opacity), 1.6f);
        tag(x + 14, y + 22, opacity);
    }
    // which colour is whose
    const float nameW = c.textWidth(ownerName, 12, Weight::Medium), meW = c.textWidth(tr(L"Tu", L"You"), 12, Weight::Medium);
    const Rect legend{12, clientRect().h - 42, meW + nameW + 68, 30};
    c.fill(legend, Color(kPanel, 0.85f), 15);
    c.circle(legend.x + 16, legend.cy(), 5, Color(paused ? kPausedPointer : kMyPointer));
    c.text(tr(L"Tu", L"You"), {legend.x + 26, legend.y, meW + 4, legend.h}, {12, Weight::Medium});
    c.circle(legend.x + meW + 42, legend.cy(), 5, Color(kOwnerPointer));
    c.text(ownerName, {legend.x + meW + 52, legend.y, nameW + 4, legend.h}, {12, Weight::Medium});
    if (paused) {
        const std::wstring text =
            ownerName +
            (inside(owner.x, owner.y)
                 ? tr(L" sta usando il mouse: il tuo è in pausa", L" is using the mouse: yours is paused")
                 : tr(L" usa il mouse su un altro schermo: il tuo è in pausa",
                      L" is using the mouse on another screen: yours is paused"));
        const float areaW = clientRect().w - (panel_ == Panel::None ? 0 : kPanelWidth);
        const float w = std::min(areaW - 24, c.textWidth(text, 13, Weight::Medium) + 44);
        const Rect r{(areaW - w) / 2, clientRect().h - 86, w, 36};
        c.fill(r, Color(kOwnerPointer, 0.95f), 18);
        c.text(text, r.inset(14, 0), {13, Weight::Medium, Color(kInk), Align::Center});
    }
}

void SessionWindow::togglePanel(Panel panel) {
    releaseRemoteInput();
    panel_ = panel_ == panel ? Panel::None : panel;
    popup_ = Popup::None;
    ui_.clearFocus();
    if (panel_ == Panel::Chat) ui_.focus("chat.input");
    invalidate();
}

Rect SessionWindow::toolbarRect() const {
    const float w = collapsed_ ? kPillWidth : 8 + 16 + barItems_ * kBarStep + 2 * 13 + 2 + 52 + 8;
    const float h = collapsed_ ? kPillHeight : kBarHeight;
    const float areaW = clientRect().w - (panel_ == Panel::None ? 0 : kPanelWidth);
    auto along = [](float share, float size, float room) {
        const float free = room - size - 2 * kBarMargin;
        return free > 0 ? kBarMargin + share * free : (room - size) / 2;
    };
    return {std::max(0.0f, along(gBarX, w, areaW)), along(gBarY, h, clientRect().h), w, h};
}

// Follows the mouse while the toolbar is held: inside the window, drawn to its edges.
void SessionWindow::moveToolbar(Ui& ui) {
    if (!barHeld_) return;
    if (std::abs(ui.in.x - barPressX_) > 4 || std::abs(ui.in.y - barPressY_) > 4) barMoved_ = true;
    if (barMoved_ && ui.in.x > -9999) {
        const Rect r = toolbarRect();
        const float areaW = clientRect().w - (panel_ == Panel::None ? 0 : kPanelWidth);
        auto share = [](float wanted, float size, float room) {
            const float at = snapAxis(wanted, size, 0, room, kBarSnap, kBarMargin);
            const float free = room - size - 2 * kBarMargin;
            return free > 0 ? std::clamp((at - kBarMargin) / free, 0.0f, 1.0f) : 0.5f;
        };
        gBarX = share(ui.in.x - barHoldX_, r.w, areaW);
        gBarY = share(ui.in.y - barHoldY_, r.h, clientRect().h);
    }
    if (!ui.in.down) barHeld_ = false;
}

// A press on a part of the toolbar that is not a button takes hold of it.
void SessionWindow::holdToolbar(Ui& ui) {
    const Rect r = toolbarRect();
    if (!r.contains(ui.in.x, ui.in.y) || !ui.hovered(r)) return;
    // the folded pill is one button as a whole: pressed and moved it drags, else it opens
    const bool free = collapsed_ || !ui.isInteractive(ui.in.x, ui.in.y);
    if (free && !collapsed_) ui.setCursor(LoadCursorW(nullptr, IDC_SIZEALL));
    if (free && ui.in.pressed) {
        releaseRemoteInput();
        barHeld_ = true;
        barMoved_ = false;
        barPressX_ = ui.in.x;
        barPressY_ = ui.in.y;
        barHoldX_ = ui.in.x - r.x;
        barHoldY_ = ui.in.y - r.y;
    }
}

// Six dots, while the pointer is over the toolbar.
void SessionWindow::grip(Ui& ui, float x, float cy) {
    if (!barHeld_ && !toolbarRect().contains(ui.in.x, ui.in.y)) return;
    for (int column = 0; column < 2; ++column)
        for (int row = -1; row <= 1; ++row)
            ui.c.circle(x + column * 5.0f, cy + row * 5.0f, 1.5f, kTextSoft);
}

void SessionWindow::toolbar(Ui& ui, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    const bool multi = s.monitors.size() > 1;
    const float step = kBarStep;
    barItems_ = 11 + (multi ? 1 : 0);
    const bool dragged = barHeld_ && barMoved_;
    if (collapsed_) {
        const Rect pill = toolbarRect();
        chrome_.push_back(pill);
        c.fill(pill, Color(kPanel, 0.88f), 14);
        c.stroke(pill, kLineStrong, 14);
        if (ui.clicked("bar.expand", pill) && !dragged) {
            collapsed_ = false;
            invalidate();
        }
        holdToolbar(ui);
        grip(ui, pill.x + 14, pill.cy());
        c.path(icon::kChevronDown, {pill.cx() - 9, pill.cy() - 9, 18, 18}, kText, 1.8f);
        if (session_->unreadChat() > 0) c.circle(pill.right() - 10, pill.y + 6, 5, Color(kDanger));
        return;
    }
    const Rect bar = toolbarRect();
    chrome_.push_back(bar);
    c.fill(bar, Color(kPanel, 0.92f), 26);
    c.stroke(bar, kLineStrong, 26);
    float x = bar.x + 8 + 16;  // room for the six dots
    auto item = [&](const char* id, const char* iconPath, std::wstring_view tip, bool lit, bool enabled = true,
                    int badge = 0) {
        const Rect r{x, bar.y + 8, 36, 36};
        x += step;
        return ui.iconButton(id, r, iconPath, tip, lit ? ButtonKind::Light : ButtonKind::Ghost, enabled, badge);
    };
    auto separator = [&] {
        c.fill({x + 2, bar.y + 14, 1, 24}, kLineStrong);
        x += 13;
    };
    auto togglePopup = [&](Popup p) {
        releaseRemoteInput();
        popup_ = popup_ == p ? Popup::None : p;
        invalidate();
    };
    const bool controlling = session_->canControl();
    if (multi) {
        const Rect r{x, bar.y + 8, 36, 36};
        if (item("bar.monitor", icon::kMonitor, tr(L"Scegli monitor", L"Choose monitor"), popup_ == Popup::Monitors))
            togglePopup(Popup::Monitors);
        c.text(std::to_wstring(s.preferences.monitor + 1), {r.x, r.y - 2, r.w, r.h},
               {9.5f, Weight::SemiBold, popup_ == Popup::Monitors ? Color(kInk) : kText, Align::Center});
    }
    if (item("bar.control", s.viewOnly || !s.permissions.control ? icon::kEye : icon::kCursor,
             !s.permissions.control ? tr(L"Controllo non consentito", L"Control not allowed")
             : s.viewOnly           ? tr(L"Solo visualizzazione: attiva il controllo", L"View only: enable control")
                          : tr(L"Controllo attivo: passa a sola visualizzazione", L"Controlling: switch to view only"),
             controlling, s.permissions.control)) {
        releaseRemoteInput();
        session_->setViewOnly(!s.viewOnly);
    }
    if (item("bar.quality", icon::kSliders, tr(L"Qualità video", L"Video quality"), popup_ == Popup::Quality))
        togglePopup(Popup::Quality);
    StreamPreferences prefs = s.preferences;
    const bool audioOn = prefs.audio && s.permissions.audio && s.volume > 0;
    if (item("bar.audio", audioOn ? icon::kVolume : icon::kVolumeOff,
             !s.permissions.audio ? tr(L"Audio non consentito", L"Audio not allowed") : tr(L"Volume", L"Volume"),
             popup_ == Popup::Audio, s.permissions.audio))
        togglePopup(Popup::Audio);
    const bool clipOn = prefs.clipboard && s.permissions.clipboard;
    if (item("bar.clip", icon::kClipboard,
             !s.permissions.clipboard ? tr(L"Appunti non consentiti", L"Clipboard not allowed")
             : clipOn                 ? tr(L"Appunti condivisi: disattiva", L"Shared clipboard: turn off")
                                      : tr(L"Condividi gli appunti", L"Share the clipboard"),
             clipOn, s.permissions.clipboard)) {
        prefs.clipboard = !prefs.clipboard;
        session_->setPreferences(prefs);
    }
    separator();
    if (item("bar.chat", icon::kChat, tr(L"Chat", L"Chat"), panel_ == Panel::Chat, true,
             panel_ == Panel::Chat ? 0 : session_->unreadChat()))
        togglePanel(Panel::Chat);
    int offers = 0;
    if (auto m = session_->transfers())
        for (const auto& t : m->transfers())
            offers += !t.chat && !t.outgoing && t.state == files::TransferState::Offered;
    const bool anyFiles = s.permissions.files || s.permissions.shared;
    if (item("bar.files", icon::kFolder,
             anyFiles ? tr(L"File", L"Files") : tr(L"File non consentiti", L"Files not allowed"),
             panel_ == Panel::Files, anyFiles, panel_ == Panel::Files ? 0 : offers))
        togglePanel(Panel::Files);
    if (item("bar.shot", icon::kCamera, tr(L"Salva schermata", L"Save screenshot"), false))
        ui.defer([this] { screenshot(); });
    if (item("bar.keys", icon::kKeyboard, tr(L"Invia combinazioni di tasti", L"Send key combinations"),
             popup_ == Popup::Keys, controlling))
        togglePopup(Popup::Keys);
    separator();
    if (item("bar.stats", icon::kStats, tr(L"Statistiche", L"Statistics"), stats_)) {
        stats_ = !stats_;
        invalidate();
    }
    if (item("bar.full", fullscreen_ ? icon::kExitFullscreen : icon::kFullscreen,
             tr(L"Schermo intero (Ctrl+Alt+Invio)", L"Full screen (Ctrl+Alt+Enter)"), false))
        ui.defer([this] { setFullscreen(!fullscreen_); });
    if (item("bar.collapse", icon::kChevronUp, tr(L"Nascondi barra", L"Hide toolbar"), false)) {
        collapsed_ = true;
        popup_ = Popup::None;
        invalidate();
    }
    const Rect end{x + 2, bar.y + 8, 52, 36};
    if (ui.iconButton("bar.disconnect", end, icon::kDisconnect, tr(L"Disconnetti", L"Disconnect"),
                      ButtonKind::Danger))
        ui.defer([this] { onClose(); });
    holdToolbar(ui);  // after the buttons: it must know where they are
    grip(ui, bar.x + 12, bar.cy());
}

void SessionWindow::popup(Ui& ui, const ViewerSnapshot& s) {
    if (popup_ == Popup::None || collapsed_) return;
    Canvas& c = ui.c;
    const float areaW = clientRect().w - (panel_ == Panel::None ? 0 : kPanelWidth);
    float w = 340, h = 0;
    if (popup_ == Popup::Monitors) h = 24 + s.monitors.size() * 48.0f;
    if (popup_ == Popup::Quality) w = 420, h = s.hostSupportsHevc ? 290.0f : 238.0f;
    if (popup_ == Popup::Keys) h = 380;  // fits the smallest window
    if (popup_ == Popup::Audio) {
        if (!s.permissions.audio) {
            popup_ = Popup::None;
            return;
        }
        w = 380, h = 148 + (mixerOpen_ ? 8 + mixerHeight(s) : 0);
    }
    const Rect bar = toolbarRect();
    const float below = bar.bottom() + 8;
    const float top = below + h <= clientRect().h - 8 ? below : std::max(8.0f, bar.y - 8 - h);
    const Rect box{std::clamp(bar.cx() - w / 2, 8.0f, std::max(8.0f, areaW - w - 8)), top, w, h};
    chrome_.push_back(box);
    // The popup is drawn on top of everything below it and takes the mouse exclusively.
    ui.setPopup(box);
    ui.enterPopup();
    c.fill(box, Color(kPanel, 0.97f), 24);
    c.stroke(box, kLineStrong, 24);
    Rect in = box.inset(14, 12);
    StreamPreferences prefs = s.preferences;
    if (popup_ == Popup::Monitors) {
        for (size_t i = 0; i < s.monitors.size(); ++i) {
            const auto& m = s.monitors[i];
            const std::wstring text = std::to_wstring(i + 1) + L"  ·  " + std::to_wstring(m.width) + L" × " +
                                      std::to_wstring(m.height) +
                                      (m.primary ? tr(L"  ·  principale", L"  ·  primary") : L"");
            if (ui.button("popup.monitor" + std::to_string(i), in.takeTop(40, 8), text,
                          static_cast<int>(i) == prefs.monitor ? ButtonKind::Light : ButtonKind::Ghost,
                          icon::kMonitor)) {
                prefs.monitor = static_cast<int>(i);
                session_->setPreferences(prefs);
                popup_ = Popup::None;
            }
        }
    } else if (popup_ == Popup::Audio) {
        audioPopup(ui, in, s);
    } else if (popup_ == Popup::Quality) {
        auto row = [&](const wchar_t* title, const char* id, const std::vector<std::wstring>& labels, int current) {
            c.text(title, in.takeTop(18, 4), {12, Weight::Light, kTextDim});
            return ui.segmented(id, in.takeTop(36, 10), labels, current);
        };
        const int q = row(tr(L"Qualità", L"Quality"), "popup.quality",
                          {tr(L"Auto", L"Auto"), tr(L"Fluida", L"Smooth"), tr(L"Nitida", L"Sharp"),
                           tr(L"Risparmio", L"Saver")},
                          static_cast<int>(prefs.quality));
        const int heights[] = {0, 2160, 1440, 1080, 720};
        int current = 0;
        for (int i = 0; i < 5; ++i)
            if (heights[i] == prefs.maxHeight) current = i;
        const int r = row(tr(L"Risoluzione massima", L"Maximum resolution"), "popup.height",
                          {tr(L"Nativa", L"Native"), L"4K", L"1440p", L"1080p", L"720p"}, current);
        const int rates[] = {30, 60, 120, 144};
        int rate = 0;
        while (rate < 3 && rates[rate] < prefs.fps) ++rate;
        const int f = row(L"FPS", "popup.fps", {L"30", L"60", L"120", L"144"}, rate);
        int codec = prefs.hevc ? 1 : 0;
        if (s.hostSupportsHevc)
            codec = row(tr(L"Codec", L"Codec"), "popup.codec", {L"H.264", L"H.265"}, codec);
        if (q != static_cast<int>(prefs.quality) || r != current || f != rate ||
            codec != (prefs.hevc ? 1 : 0)) {
            prefs.quality = static_cast<Quality>(q);
            prefs.maxHeight = heights[r];
            prefs.fps = rates[f];
            prefs.hevc = codec == 1;
            session_->setPreferences(prefs);
        }
    } else {
        const struct {
            const wchar_t* it;
            const wchar_t* en;
            std::vector<UINT> keys;
        } combos[] = {
            {L"Tasto Windows", L"Windows key", {VK_LWIN}},
            {L"Alt + Tab", L"Alt + Tab", {VK_LMENU, VK_TAB}},
            {L"Gestione attività  (Ctrl+Maiusc+Esc)", L"Task Manager  (Ctrl+Shift+Esc)",
             {VK_LCONTROL, VK_LSHIFT, VK_ESCAPE}},
            {L"Mostra desktop  (Win+D)", L"Show desktop  (Win+D)", {VK_LWIN, 'D'}},
            {L"Esegui  (Win+R)", L"Run  (Win+R)", {VK_LWIN, 'R'}},
            {L"Chiudi finestra  (Alt+F4)", L"Close window  (Alt+F4)", {VK_LMENU, VK_F4}},
        };
        c.text(tr(L"Tastiera", L"Keyboard"), in.takeTop(18, 4), {12, Weight::Light, kTextDim});
        const int mode = ui.segmented("popup.keyboard", in.takeTop(36, 4),
                                      {tr(L"Automatica", L"Automatic"), tr(L"Tasti fisici", L"Physical keys")},
                                      physicalKeys_ ? 1 : 0);
        if (mode != (physicalKeys_ ? 1 : 0)) {
            releaseRemoteInput();
            physicalKeys_ = mode == 1;
            App::get().engine().config().update([&](Settings& v) { v.physicalKeys = physicalKeys_; });
            invalidate();
        }
        const uint32_t theirs = session_->hostLayout();
        const bool differ = theirs && theirs != input::layoutId(GetKeyboardLayout(0));
        c.text(physicalKeys_ ? tr(L"Ogni tasto è letto con il layout dell'altro PC (utile nei giochi).",
                                  L"Each key is read with the other PC's layout (useful in games).")
               : !theirs     ? tr(L"L'altro PC non comunica il suo layout: invio i tasti.",
                                  L"The other PC does not report its layout: sending keys.")
               : differ      ? tr(L"Layout diversi: l'altro PC riceve i caratteri che scrivi tu.",
                                  L"Different layouts: the other PC gets the characters you type.")
                             : tr(L"Stesso layout sui due PC.", L"Same layout on both PCs."),
               in.takeTop(30, 6), {11.5f, Weight::Light, kTextDim, Align::Center, Align::Center, true});
        int i = 0;
        for (const auto& combo : combos)
            if (ui.button("popup.key" + std::to_string(i++), in.takeTop(32, 4), tr(combo.it, combo.en),
                          ButtonKind::Ghost)) {
                sendKeys(combo.keys);
                popup_ = Popup::None;
            }
        c.text(tr(L"Ctrl+Alt+Canc non è inviabile: Windows lo protegge.",
                  L"Ctrl+Alt+Del cannot be sent: Windows protects it."),
               in, {11.5f, Weight::Light, kTextDim, Align::Center, Align::Center, true});
    }
    ui.leavePopup();
}

// The height of the list of applications, scrolling when the window is too small for all.
float SessionWindow::mixerHeight(const ViewerSnapshot& s) const {
    if (!s.mixerSupported || s.apps.empty()) return 48;
    const float room = std::max(124.0f, clientRect().h - 70 - 148 - 8 - 16);
    return std::min(room, s.apps.size() * 62.0f);
}

// Volume of the remote computer as heard here: everything, and application by application.
void SessionWindow::audioPopup(Ui& ui, Rect in, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    StreamPreferences prefs = s.preferences;
    auto percent = [](float v) { return std::to_wstring(static_cast<int>(v * 100 + 0.5f)) + L"%"; };
    // mute button, slider and value on one line; returns whether the button was pressed
    auto line = [&](const std::string& id, Rect r, float& value, bool muted, bool& moved) {
        const Rect button = r.takeLeft(36, 8);
        const Rect number = r.takeRight(44, 4);
        const bool pressed = ui.iconButton(id + ".mute", {button.x, button.cy() - 17, 34, 34},
                                           muted || value <= 0 ? icon::kVolumeOff : icon::kVolume,
                                           muted ? tr(L"Riattiva", L"Unmute") : tr(L"Disattiva", L"Mute"),
                                           muted ? ButtonKind::Light : ButtonKind::Ghost);
        if (muted) c.pushOpacity(0.45f);
        moved = ui.slider(id + ".level", r, value);
        if (muted) c.popOpacity();
        c.text(muted ? tr(L"muto", L"muted") : percent(value), number,
               {12, Weight::Medium, muted ? kTextDim : kText, Align::End});
        return pressed;
    };

    c.text(tr(L"Volume generale", L"Main volume"), in.takeTop(18, 6), {12, Weight::Light, kTextDim});
    float volume = s.volume;
    bool moved = false;
    const bool mute = line("popup.audio", in.takeTop(36, 4), volume, !prefs.audio, moved);
    if (moved) session_->setVolume(volume), audioDirty_ = true;
    if (mute || (moved && !prefs.audio)) {
        prefs.audio = mute ? !prefs.audio : true;  // moving the slider also unmutes
        session_->setPreferences(prefs);
        audioDirty_ = true;
    }
    c.text(tr(L"Cambia solo quello che senti tu.", L"Only changes what you hear."), in.takeTop(16, 8),
           {11.5f, Weight::Light, kTextDim, Align::Center});
    if (ui.button("popup.mixer.toggle", in.takeTop(36, 8), tr(L"Mixer applicazioni", L"Application mixer"),
                  mixerOpen_ ? ButtonKind::Subtle : ButtonKind::Ghost,
                  mixerOpen_ ? icon::kChevronUp : icon::kChevronDown)) {
        mixerOpen_ = !mixerOpen_;
        invalidate();
    }
    if (!mixerOpen_) return;
    const Rect list{in.x, in.y, in.w, mixerHeight(s)};
    if (!s.mixerSupported || s.apps.empty()) {
        c.text(!s.mixerSupported
                   ? tr(L"Sull'altro PC serve FeliDesk 1.7.0 o più recente e un Windows aggiornato.",
                        L"The other PC needs FeliDesk 1.7.0 or later and an up to date Windows.")
                   : tr(L"Nessuna applicazione sta usando l'audio.", L"No application is using audio."),
               list, {11.5f, Weight::Light, kTextSoft, Align::Center, Align::Center, true});
        return;
    }
    const float offset = ui.beginScroll("popup.mixer", list);
    float y = list.y - offset;
    for (const RemoteApp& app : s.apps) {
        Rect row{list.x, y, list.w - 8, 62};
        y += 62;
        if (row.bottom() < list.y || row.y > list.bottom()) continue;
        Rect title = row.takeTop(20, 2);
        if (app.active) c.circle(title.right() - 6, title.cy(), 4, Color(kSuccess));
        title.w -= 18;
        c.pushClip(title);
        c.text(widen(app.name), {title.x + 2, title.y, 1000, title.h}, {12.5f, Weight::Medium});
        c.popClip();
        AppVolume choice = app.choice;
        bool changed = false;
        const bool pressed = line("popup.app." + app.id, row.takeTop(36), choice.volume, choice.muted, changed);
        if (pressed) choice.muted = !choice.muted;
        if (changed) choice.muted = false;
        if (pressed || changed) session_->setAppVolume(app.id, choice), audioDirty_ = true;
    }
    ui.endScroll(s.apps.size() * 62.0f);
}

// The list of applications is asked for only while it is on screen; the choices are saved
// when the slider is let go.
void SessionWindow::syncAudio(const ViewerSnapshot& s, bool mouseDown) {
    const bool watch = s.state == ViewerState::Active && popup_ == Popup::Audio && mixerOpen_ && !collapsed_;
    if (watch != watchingApps_) {
        watchingApps_ = watch;
        session_->watchApps(watch);
    }
    if (audioDirty_ && (!mouseDown || popup_ != Popup::Audio)) {
        audioDirty_ = false;
        session_->saveAudioChoices();
    }
}

void SessionWindow::sidePanel(Ui& ui) {
    Canvas& c = ui.c;
    const Rect full = clientRect();
    const Rect panel{full.w - kPanelWidth, 0, kPanelWidth, full.h};
    chrome_.push_back(panel);
    c.fill(panel, Color(kPanel));
    c.fill({panel.x, panel.y, 1, panel.h}, kLineStrong);
    Rect in = panel.inset(14, 14);
    Rect head = in.takeTop(34, 12);
    if (ui.iconButton("panel.close", head.takeRight(34, 8), icon::kClose, tr(L"Chiudi pannello", L"Close panel")))
        ui.defer([this] { togglePanel(panel_); });
    c.text(panel_ == Panel::Chat ? tr(L"Chat", L"Chat") : tr(L"File", L"Files"), head.inset(4, 0),
           {18, Weight::Medium});
    if (panel_ == Panel::Chat) {
        chat_.draw(ui, in, session_, hwnd_);
    } else {
        const Permissions p = session_->snapshot().permissions;
        files_.draw(ui, in, session_, p.files || p.shared, p.files, p.shared, hwnd_);
    }
}

void SessionWindow::statsCard(Ui& ui, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    const auto v = session_->receiver().stats();
    const auto p = session_->peerStats();
    wchar_t buf[96];
    std::vector<std::pair<std::wstring, std::wstring>> rows;
    swprintf_s(buf, L"%d × %d", v.width, v.height);
    rows.push_back({tr(L"Risoluzione", L"Resolution"), buf});
    swprintf_s(buf, L"%.0f", v.fps);
    rows.push_back({L"FPS", buf});
    swprintf_s(buf, L"%.2f Mbit/s", v.kbps / 1000.0);
    rows.push_back({L"Bitrate", buf});
    if (v.latencyMs >= 0)
        swprintf_s(buf, L"%.0f ms", v.latencyMs);
    else
        wcscpy_s(buf, L"—");
    rows.push_back({tr(L"Latenza video", L"Video latency"), buf});
    const int rtt = session_->roundTripMs();
    rows.push_back({L"Ping", rtt >= 0 ? std::to_wstring(rtt) + L" ms" : L"—"});
    swprintf_s(buf, L"%.1f ms", v.decodeMs);
    rows.push_back({tr(L"Decodifica", L"Decoding"), buf});
    rows.push_back({L"Codec", std::wstring(v.codec == Codec::Hevc ? L"H.265" : L"H.264") +
                                  (v.hardwareDecoder ? L" · GPU" : L" · CPU")});
    std::wstring route = p.localType.empty() ? L"—"
                         : p.relayed         ? tr(L"Tramite relay", L"Via relay")
                                             : tr(L"Diretto (P2P)", L"Direct (P2P)");
    if (!p.localType.empty()) route += p.ipv6 ? L" · IPv6" : L" · IPv4";
    rows.push_back({tr(L"Percorso", L"Route"), route});
    rows.push_back({tr(L"Fotogrammi persi", L"Lost frames"), std::to_wstring(v.framesLost)});
    rows.push_back({tr(L"Durata", L"Duration"),
                    formatDuration(s.activeSinceMs ? (steadyMs() - s.activeSinceMs) / 1000 : 0)});
    const Rect card{14, 74, 270, 24 + rows.size() * 23.0f};
    chrome_.push_back(card);
    c.fill(card, Color(kPanel, 0.88f), 22);
    c.stroke(card, kLine, 22);
    Rect in = card.inset(16, 12);
    for (const auto& [name, value] : rows) {
        const Rect r = in.takeTop(23);
        c.text(name, {r.x, r.y, 110, r.h}, {12, Weight::Light, kTextDim});
        c.text(value, {r.x + 104, r.y, r.w - 104, r.h}, {12.5f, Weight::Medium, kText, Align::End});
    }
}

void SessionWindow::overlay(Ui& ui, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    const float areaW = clientRect().w - (panel_ == Panel::None ? 0 : kPanelWidth);
    if (s.state == ViewerState::Reconnecting) c.fill({0, 0, areaW, clientRect().h}, Color(kBlack, 0.55f));
    const bool ended = s.state == ViewerState::Ended;
    const bool waiting = s.state == ViewerState::WaitingApproval;
    const float w = 480, h = ended ? 270.0f : waiting ? 320.0f : 230.0f;
    const Rect card{areaW / 2 - w / 2, clientRect().h / 2 - h / 2, w, h};
    chrome_.push_back(card);
    c.fill(card, Color(kPanel, 0.94f), 30);
    c.stroke(card, kLineStrong, 30);
    Rect in = card.inset(30, 24);
    Rect symbol = in.takeTop(52, 12);
    if (ended) {
        c.circle(symbol.cx(), symbol.cy(), 25, kChip);
        c.path(icon::kDisconnect, {symbol.cx() - 13, symbol.cy() - 13, 26, 26}, kText, 1.7f);
    } else {
        const float angle = static_cast<float>(steadyMs() % 1100) / 1100.0f * 360;
        c.ring(symbol.cx(), symbol.cy(), 22, kChip, 4);
        c.arc(symbol.cx(), symbol.cy(), 22, angle, 100, Color(kBlue), 4);
        ui.animate();
    }
    std::wstring title;
    switch (s.state) {
        case ViewerState::Connecting: title = tr(L"Connessione in corso…", L"Connecting…"); break;
        case ViewerState::Authenticating: title = tr(L"Verifica sicura…", L"Securing the connection…"); break;
        case ViewerState::WaitingApproval: title = tr(L"In attesa di conferma", L"Waiting for approval"); break;
        case ViewerState::Reconnecting: title = tr(L"Riconnessione…", L"Reconnecting…"); break;
        case ViewerState::Ended: title = tr(L"Sessione terminata", L"Session ended"); break;
        default: break;
    }
    c.text(title, in.takeTop(30, 4), {20, Weight::Medium, kText, Align::Center});
    c.text((s.peerName.empty() ? L"" : widen(s.peerName) + L"  ·  ") + formatId(s.peerId), in.takeTop(22, 10),
           {13, Weight::Light, kTextSoft, Align::Center});
    if (waiting) {
        c.text(widen(s.sas), in.takeTop(46, 2), {34, Weight::SemiBold, Color(kWhite), Align::Center, Align::Center,
                                                 false, 2});
        c.text(tr(L"Codice di verifica: deve essere identico sull'altro computer.",
                  L"Verification code: it must match on the other computer."),
               in.takeTop(36, 8), {12, Weight::Light, kTextDim, Align::Center, Align::Center, true});
    }
    if (ended) {
        c.text(endReasonText(s.endReason), in.takeTop(62, 12),
               {13.5f, Weight::Regular, s.endReason == "keymismatch" || s.endReason == "mitm" ? Color(0xFF9A9E)
                                                                                           : kTextSoft,
                Align::Center, Align::Center, true});
    }
    Rect buttons = in.takeBottom(42);
    if (ended) {
        const float half = (buttons.w - 10) / 2;
        if (ui.button("end.close", buttons.takeLeft(half, 10), tr(L"Chiudi", L"Close"), ButtonKind::Ghost))
            ui.defer([this] { onClose(); });
        if (ui.button("end.retry", buttons, tr(L"Riprova", L"Try again"), ButtonKind::Primary)) {
            const std::string id = s.peerId;
            ui.defer([this, id] {
                onClose();
                App::get().reconnectPrompt(id);
            });
        }
    } else if (ui.button("end.cancel", {buttons.cx() - 90, buttons.y, 180, buttons.h}, tr(L"Annulla", L"Cancel"),
                         ButtonKind::Ghost)) {
        ui.defer([this] { onClose(); });
    }
}

void SessionWindow::setFullscreen(bool on) {
    if (on == fullscreen_ || !hwnd_) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    if (on) {
        MONITORINFO mi{sizeof mi};
        if (!GetWindowPlacement(hwnd_, &placement_) ||
            !GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi))
            return;
        fullscreen_ = true;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        fullscreen_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    invalidate();
}

void SessionWindow::screenshot() {
    GfxCore& core = GfxCore::get();
    Bitmap image;
    try {
        session_->receiver().withFrame([&](ID3D11Texture2D* frame, int w, int h) {
            const auto& d = core.device();
            auto rgb = video::createTexture(d.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET);
            auto staging = video::createTexture(d.device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0,
                                                D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
            video::Converter converter(d);
            const RECT all{0, 0, w, h};
            const float black[4] = {0, 0, 0, 1};
            converter.toRgb(frame, all, rgb.Get(), all, black);
            d.context->CopyResource(staging.Get(), rgb.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(d.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
            image.width = w;
            image.height = h;
            image.bgra.resize(static_cast<size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y)
                memcpy(image.bgra.data() + static_cast<size_t>(y) * w * 4,
                       static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch,
                       static_cast<size_t>(w) * 4);
            d.context->Unmap(staging.Get(), 0);
            for (size_t i = 3; i < image.bgra.size(); i += 4) image.bgra[i] = 255;
        });
    } catch (const std::exception& e) {
        FD_WARN("screenshot failed: {}", e.what());
    }
    bool saved = false;
    fs::path file;
    if (image.width) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        swprintf_s(name, L"FeliDesk %04u-%02u-%02u %02u.%02u.%02u.png", t.wYear, t.wMonth, t.wDay, t.wHour,
                   t.wMinute, t.wSecond);
        file = uniquePath(knownFolder(FOLDERID_Pictures) / L"FeliDesk" / name);
        saved = savePng(image, file);
    }
    toast_ = saved ? tr(L"Schermata salvata in Immagini\\FeliDesk", L"Screenshot saved to Pictures\\FeliDesk")
                   : tr(L"Impossibile salvare la schermata", L"Could not save the screenshot");
    toastUntil_ = steadyMs() + 2800;
    invalidate();
}

void SessionWindow::sendKeys(const std::vector<UINT>& keys) {
    auto event = [&](UINT vk, bool down) {
        const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::Key);
        e.scan = static_cast<uint16_t>(scan & 0xFF);
        e.vk = static_cast<uint16_t>(vk);
        e.flags = (down ? kInputDown : 0) | ((scan & 0xE000) || vk == VK_LWIN ? kInputExtended : 0);
        session_->sendInput(e);
    };
    for (UINT k : keys) event(k, true);
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) event(*it, false);
}

void SessionWindow::releaseRemoteInput() {
    if (buttonsDown_ || keyboard_.holding()) {
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::ReleaseAll);
        session_->sendInput(e);
    }
    buttonsDown_ = 0;
    keyboard_.reset();
}

bool SessionWindow::overChrome(float x, float y) const {
    return std::any_of(chrome_.begin(), chrome_.end(), [&](const Rect& r) { return r.contains(x, y); });
}

bool SessionWindow::toNormalized(float x, float y, uint16_t& nx, uint16_t& ny, bool clampInside) const {
    if (video_.w < 1 || video_.h < 1 || (!clampInside && !video_.contains(x, y))) return false;
    const float fx = std::clamp((x - video_.x) / video_.w, 0.0f, 1.0f);
    const float fy = std::clamp((y - video_.y) / video_.h, 0.0f, 1.0f);
    nx = static_cast<uint16_t>(fx * 65535 + 0.5f);
    ny = static_cast<uint16_t>(fy * 65535 + 0.5f);
    return true;
}

// Returns true if the mouse message was consumed by the remote computer.
bool SessionWindow::forwardMouse(UINT m, WPARAM w, LPARAM l) {
    if (!session_->canControl() || barHeld_) return false;
    POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    const bool wheel = m == WM_MOUSEWHEEL || m == WM_MOUSEHWHEEL;
    if (wheel) ScreenToClient(hwnd_, &p);
    const float x = p.x / dpiScale(), y = p.y / dpiScale();
    const bool dragging = buttonsDown_ != 0;
    if (!dragging && (overChrome(x, y) || popup_ != Popup::None)) return false;
    InputEvent e{};
    if (!toNormalized(x, y, e.x, e.y, dragging)) return false;
    int button = -1;
    bool down = false;
    switch (m) {
        case WM_MOUSEMOVE: e.type = static_cast<uint8_t>(InputType::MouseMove); break;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: button = 0; down = true; break;
        case WM_LBUTTONUP: button = 0; break;
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: button = 1; down = true; break;
        case WM_RBUTTONUP: button = 1; break;
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: button = 2; down = true; break;
        case WM_MBUTTONUP: button = 2; break;
        case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
            button = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 3 : 4;
            down = true;
            break;
        case WM_XBUTTONUP: button = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 3 : 4; break;
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            e.type = static_cast<uint8_t>(InputType::Wheel);
            e.data = static_cast<int16_t>(GET_WHEEL_DELTA_WPARAM(w));
            e.flags = kInputHasPosition | (m == WM_MOUSEHWHEEL ? kInputHorizontal : 0);
            break;
        default: return false;
    }
    if (button >= 0) {
        // a release without a forwarded press belongs to the local interface
        if (!down && !(buttonsDown_ & (1u << button))) return false;
        e.type = static_cast<uint8_t>(InputType::MouseButton);
        e.data = static_cast<int16_t>(button);
        e.flags = kInputHasPosition | (down ? kInputDown : 0);
        if (down) {
            ui_.clearFocus();
            buttonsDown_ |= 1u << button;
            SetCapture(hwnd_);
        } else {
            buttonsDown_ &= ~(1u << button);
            if (!buttonsDown_) ReleaseCapture();
        }
    }
    session_->sendInput(e);
    return true;
}

void SessionWindow::installKeyboardHook(bool on) {
    if (on && !hook_) {
        gKeyboardTarget = this;
        // the low level hook also catches system keys such as Windows and Alt+Tab
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
    } else if (on) {
        gKeyboardTarget = this;
    } else if (!on && hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
        if (gKeyboardTarget == this) gKeyboardTarget = nullptr;
        releaseRemoteInput();
    }
}

LRESULT CALLBACK SessionWindow::keyboardProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && gKeyboardTarget) {
        const auto& key = *reinterpret_cast<KBDLLHOOKSTRUCT*>(l);
        const bool down = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
        const bool remoteOperator =
            key.dwExtraInfo == fd::input::kInjectedTag ||
            ((key.flags & LLKHF_INJECTED) && fd::input::remoteControlActive());
        if (!remoteOperator && gKeyboardTarget->onRemoteKey(key, down)) return 1;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// Runs inside the system keyboard hook: must stay fast.
bool SessionWindow::onRemoteKey(const KBDLLHOOKSTRUCT& key, bool down) {
    if (!hwnd_ || GetForegroundWindow() != hwnd_) return false;
    const bool ctrl = keyboard_.controlHeld() || GetAsyncKeyState(VK_CONTROL) < 0;
    const bool alt = (key.flags & LLKHF_ALTDOWN) != 0 || keyboard_.altHeld();
    if (key.vkCode == VK_RETURN && ctrl && alt) {
        if (down) PostMessageW(hwnd_, kFullscreenKey, 0, 0);
        return true;
    }
    // typing in the chat or in a popup stays local
    if (ui_.textFocused() || popup_ != Popup::None || !session_->canControl()) return false;
    if (key.vkCode == VK_F12 && ctrl && alt) return false;  // local emergency hotkey
    const HKL mine = GetKeyboardLayout(0);
    const uint32_t theirs = session_->hostLayout();
    // with the same layout keys stay keys, exactly as typed
    const bool characters = !physicalKeys_ && theirs && theirs != input::layoutId(mine);
    input::LocalKey k;
    k.vk = key.vkCode;
    k.scan = key.scanCode;
    k.extended = (key.flags & LLKHF_EXTENDED) != 0;
    k.down = down;
    k.capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    k.shift = GetAsyncKeyState(VK_SHIFT) < 0;
    const input::KeyResult result = keyboard_.key(k, input::layoutCharMap(mine), characters);
    for (const InputEvent& e : result.events) session_->sendInput(e);
    return result.consume;
}

HCURSOR SessionWindow::remoteCursor(const video::CursorState& cursor, bool paused) {
    if (cursor.pixels.empty()) return LoadCursorW(nullptr, IDC_ARROW);
    if (cursor_ && cursor.shapeSerial == cursorSerial_ && paused == cursorPaused_) return cursor_;
    const Bytes tinted = tintPointer(cursor.pixels, paused ? kPausedPointer : kMyPointer, paused ? 0.6f : 1.0f);
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof header;
    header.bV5Width = cursor.width;
    header.bV5Height = -cursor.height;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    HBITMAP mask = CreateBitmap(cursor.width, cursor.height, 1, 1, nullptr);
    HCURSOR created = nullptr;
    if (color && mask && bits) {
        memcpy(bits, tinted.data(), tinted.size());
        ICONINFO info{};
        info.fIcon = FALSE;
        info.xHotspot = static_cast<DWORD>(cursor.hotX);
        info.yHotspot = static_cast<DWORD>(cursor.hotY);
        info.hbmMask = mask;
        info.hbmColor = color;
        created = CreateIconIndirect(&info);
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    if (!created) return LoadCursorW(nullptr, IDC_ARROW);
    if (cursor_) {
        SetCursor(created);
        DestroyIcon(cursor_);
    }
    cursor_ = created;
    cursorSerial_ = cursor.shapeSerial;
    cursorPaused_ = paused;
    return cursor_;
}

LRESULT SessionWindow::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case kFrame:
            *framePending_ = false;
            renderFrame();
            return 0;
        case kCursor: {
            // While controlling, the local pointer already moves by itself: only a new shape
            // needs drawing. Redrawing for every position would take time away from input.
            const video::CursorState cursor = session_->cursor();
            const uint64_t owner = session_->owner().serial;
            if (!session_->canControl() || cursor.shapeSerial != seenShape_ || cursor.visible != seenVisible_ ||
                owner != seenOwner_)
                invalidate();
            seenOwner_ = owner;
            seenShape_ = cursor.shapeSerial;
            seenVisible_ = cursor.visible;
            return 0;
        }
        case kFullscreenKey:
            setFullscreen(!fullscreen_);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(w) != WA_INACTIVE && !detached_)
                installKeyboardHook(session_->canControl());
            else
                installKeyboardHook(false);
            break;
        case WM_KILLFOCUS:
            releaseRemoteInput();
            break;
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            // a click outside an open popup closes it
            if ((m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) && popup_ != Popup::None) {
                const float x = GET_X_LPARAM(l) / dpiScale(), y = GET_Y_LPARAM(l) / dpiScale();
                if (!overChrome(x, y)) {
                    popup_ = Popup::None;
                    invalidate();
                    return 0;
                }
            }
            if (!detached_ && !fd::input::currentMessageIsRemote() && forwardMouse(m, w, l)) {
                if (m != WM_MOUSEWHEEL && m != WM_MOUSEHWHEEL) {
                    // plain movements over the picture change nothing in this window
                    const bool redraw = m != WM_MOUSEMOVE || overChrome(ui_.in.x, ui_.in.y) ||
                                        !video_.contains(ui_.in.x, ui_.in.y);
                    ui_.in.x = GET_X_LPARAM(l) / dpiScale();
                    ui_.in.y = GET_Y_LPARAM(l) / dpiScale();
                    if (redraw) invalidate();
                }
                return m == WM_XBUTTONDOWN || m == WM_XBUTTONUP || m == WM_XBUTTONDBLCLK;
            }
            break;
        }
        case WM_DROPFILES: {
            // sending files from here to a third computer is up to the person at this one
            if (fd::input::latestActionInjected()) {
                DragFinish(reinterpret_cast<HDROP>(w));
                return 0;
            }
            const auto dropped = FilesPanel::droppedFiles(reinterpret_cast<HDROP>(w));
            const auto s = session_->snapshot();
            auto manager = session_->transfers();
            if (panel_ == Panel::Chat) {
                ChatPanel::attach(session_, dropped);
                invalidate();
            } else if (manager && (s.permissions.files || s.permissions.shared) && !dropped.empty()) {
                std::vector<fs::path> paths(dropped.begin(), dropped.end());
                const std::string folder = panel_ == Panel::Files ? files_.uploadTarget(*manager) : std::string();
                std::thread([manager, paths, folder] { manager->sendPaths(paths, false, folder); }).detach();
                panel_ = Panel::Files;
                invalidate();
            }
            return 0;
        }
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
            if (hook_ && session_->canControl()) return 0;
            break;
        case WM_NCDESTROY:
            installKeyboardHook(false);
            break;
    }
    return Window::handle(m, w, l);
}

}  // namespace fd::ui
