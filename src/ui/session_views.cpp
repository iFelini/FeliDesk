// What the window of a session draws over the picture of the other computer, on both systems: the
// toolbar and its choices, the side panels, the two pointers, the statistics and the notices.
#include "ui/session_window.h"

#include <algorithm>
#include <cmath>

#include "ui/app.h"
#include "ui/pointer_use.h"
#include "ui/snap.h"
#include "ui/strings.h"
#ifdef _WIN32
#include "input/injector.h"
#endif

namespace fd::ui {

using namespace theme;

namespace {
constexpr float kBarHeight = 52, kBarStep = 42, kPillWidth = 96, kPillHeight = 28;
constexpr float kBarMargin = 10, kBarSnap = 28;
// where the toolbar was left, as a share of the free room: 0 and 1 are the edges, so a bar
// resting against one stays there when the window changes size
float gBarX = 0.5f, gBarY = 0.0f;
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

void SessionWindow::draw(Ui& ui) {
    const auto s = session_->snapshot();
    chrome_.clear();
    const bool live = s.state == ViewerState::Active || s.state == ViewerState::Reconnecting;
    paintVideo(ui, s);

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
        ui.setCursor(cursor.visible ? remoteCursor(cursor, paused) : hiddenCursor());
    if (remoteW_ <= 0) return;
    int sourceW = remoteW_, sourceH = remoteH_;
    if (s.preferences.monitor >= 0 && s.preferences.monitor < static_cast<int>(s.monitors.size())) {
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
            // the name only once it rests
            const uint64_t now = steadyMs();
            if (cursor.x != restX_ || cursor.y != restY_) {
                restX_ = cursor.x;
                restY_ = cursor.y;
                restSince_ = now;
            }
            if (now - restSince_ >= 600)
                tag(video_.x + cursor.x * kx + 10, video_.y + cursor.y * ky + 16, 1.0f);
            else
                ui.animate();
        }
        return;
    }
    if (!owner.known) return;  // an older version on the other side
    if (inside(owner.x, owner.y)) {
        const float x = video_.x + owner.x * kx, y = video_.y + owner.y * ky;
        const float opacity = owner.active ? 1.0f : kFadedPointer;
        const Rect arrow{x - 3.2f, y - 1.6f, 19.2f, 19.2f};  // the tip of the drawing lies on the spot
        c.path("M4 2 L4 19.5 L8.6 15.4 L11.6 22 L15 20.4 L12.1 14 L18.5 14 Z", arrow, Color(kOwnerPointer, opacity),
               1, true);
        c.path("M4 2 L4 19.5 L8.6 15.4 L11.6 22 L15 20.4 L12.1 14 L18.5 14 Z", arrow, Color(kWhite, opacity), 1.4f);
        if (!owner.active) tag(x + 10, y + 16, opacity);  // the name only once it rests
    }
    // which colour is whose
    const float nameW = c.textWidth(ownerName, 12, Weight::Medium), meW = c.textWidth(tr(L"Tu", L"You"), 12, Weight::Medium);
    const Rect legend{12, clientRect().h - 42, meW + nameW + 68, 30};
    c.fill(legend, Color(kPanel, 0.85f), 15);
    c.circle(legend.x + 16, legend.cy(), 5, Color(kMyPointer, paused ? kFadedPointer : 1.0f));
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
    if (collapsed_) {
        const Rect pill = toolbarRect();
        chrome_.push_back(pill);
        c.fill(pill, Color(kPanel, 0.88f), 14);
        c.stroke(pill, kLineStrong, 14);
        // The pill follows the mouse, so a drag ends over it too: only a press that did not
        // move opens it. barMoved_ lasts until the next press.
        if (ui.clicked("bar.expand", pill) && !barMoved_) {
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
#ifdef _WIN32
    if (popup_ == Popup::Quality && Canvas::canPresentAtOnce()) h += 64;
#endif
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
#ifdef _WIN32
        if (Canvas::canPresentAtOnce()) {
            const int shown = row(tr(L"Immagine sullo schermo", L"Picture on screen"), "popup.present",
                                  {tr(L"Subito", L"At once"), tr(L"Senza tagli", L"No tearing")}, atOnce_ ? 0 : 1);
            if (shown != (atOnce_ ? 0 : 1)) {
                atOnce_ = shown == 0;
                App::get().engine().config().update([&](Settings& v) { v.pictureAtOnce = atOnce_; });
                invalidate();
            }
        }
#endif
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
#ifdef _WIN32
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
#else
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
        c.text(physicalKeys_ ? tr(L"Ogni tasto è letto con il layout dell'altro PC (utile nei giochi).",
                                  L"Each key is read with the other PC's layout (useful in games).")
               : !session_->hostLayout()
                   ? tr(L"L'altro PC non comunica il suo layout: riceve i caratteri che scrivi tu.",
                        L"The other PC does not report its layout: it gets the characters you type.")
               : !positional() ? tr(L"Layout diversi: l'altro PC riceve i caratteri che scrivi tu.",
                                    L"Different layouts: the other PC gets the characters you type.")
                               : tr(L"Stesso layout sui due PC.", L"Same layout on both PCs."),
               in.takeTop(30, 6), {11.5f, Weight::Light, kTextDim, Align::Center, Align::Center, true});
#endif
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
                   ? tr(L"L'altro PC non permette di regolare le singole applicazioni.",
                        L"The other PC cannot adjust single applications.")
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
        swprintf_s(buf, L"—");
    rows.push_back({tr(L"Latenza video", L"Video latency"), buf});
    const int rtt = session_->roundTripMs();
    rows.push_back({L"Ping", rtt >= 0 ? std::to_wstring(rtt) + L" ms" : L"—"});
    swprintf_s(buf, L"%.1f ms", v.decodeMs);
    rows.push_back({tr(L"Decodifica", L"Decoding"), buf});
#ifndef _WIN32
    // where the delay comes from, stage by stage
    auto stage = [&](const wchar_t* it, const wchar_t* en, double ms) {
        if (ms < 0) return;
        swprintf_s(buf, L"%.1f ms", ms);
        rows.push_back({tr(it, en), buf});
    };
    stage(L"Rete (andata)", L"Network (one way)", rtt >= 0 ? rtt / 2.0 : -1);
    stage(L"Cattura (là)", L"Capture (there)", v.hostCaptureMs);
    stage(L"Colori (là)", L"Colours (there)", v.hostColourMs);
    stage(L"Codifica (là)", L"Encoding (there)", v.hostEncodeMs);
    stage(L"Da là a qui", L"From there to here", v.arrivalMs);
    stage(L"Attesa qui", L"Waiting here", v.queueMs);
    stage(L"Colori", L"Colours", v.colourMs);
    stage(L"Disegno", L"Drawing", v.drawMs);
    stage(L"Totale a schermo", L"Total to screen", v.totalMs);
    swprintf_s(buf, L"%.0f · %llu", v.shownFps, static_cast<unsigned long long>(v.framesSkipped));
    rows.push_back({tr(L"Mostrati · saltati", L"Shown · skipped"), buf});
#endif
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

}  // namespace fd::ui
