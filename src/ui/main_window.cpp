#include "ui/main_window.h"

#ifdef _WIN32
#include <shellapi.h>
#endif

#include <algorithm>
#include <cmath>
#include <thread>

#include "files/share.h"
#include "ui/app.h"
#include "ui/strings.h"
#include "version.h"
#ifdef _WIN32
#include "video/decoder.h"
#include "video/encoder.h"
#else
#include "wayland/wayland_display.h"
#include "x11/x11_display.h"
#endif

namespace fd::ui {

using namespace theme;

namespace {

constexpr float kTitle = 72;
constexpr float kPad = 20;
constexpr float kGap = 16;

// "482 913 770" -> digits
std::string digitsOf(const std::wstring& s) {
    std::string out;
    for (wchar_t c : s)
        if (c >= L'0' && c <= L'9') out += static_cast<char>(c);
    return out;
}

void label(Canvas& c, const Rect& r, std::wstring_view text) { c.text(text, r, {12.5f, Weight::Light, kTextDim}); }

// The two-weight heading of the reference: a bold word followed by a light one.
void heading(Canvas& c, const Rect& r, std::wstring_view bold, std::wstring_view light, float size = 21) {
    const float w = c.textWidth(bold, size, Weight::SemiBold);
    c.text(bold, {r.x, r.y, std::min(w + 2, r.w), r.h}, {size, Weight::SemiBold});
    if (w + 8 < r.w) c.text(light, {r.x + w + 7, r.y, r.w - w - 7, r.h}, {size, Weight::Light, kTextSoft});
}

void avatar(Canvas& c, float cx, float cy, const std::string& name) {
    c.circle(cx, cy, 19, Color(kBlue, 0.28f));
    c.ring(cx, cy, 19, Color(kBlue, 0.55f));
    c.text(initials(name), {cx - 19, cy - 19, 38, 38}, {13, Weight::SemiBold, kText, Align::Center});
}

void logo(Canvas& c, float x, float cy) {
    c.logo({x, cy - 17, 34, 34});
}

Permissions permissionRows(Ui& ui, const std::string& id, Rect& area, Permissions p) {
    if (ui.toggleRow(id + ".view", area, tr(L"Vedere lo schermo", L"See the screen"), L"", p.view)) p.view = !p.view;
    if (ui.toggleRow(id + ".control", area, tr(L"Controllare mouse e tastiera", L"Control mouse and keyboard"), L"",
                     p.control))
        p.control = !p.control;
    if (ui.toggleRow(id + ".audio", area, tr(L"Ascoltare l'audio", L"Hear audio"), L"", p.audio)) p.audio = !p.audio;
    if (ui.toggleRow(id + ".files", area, tr(L"Accesso al File System", L"File system access"),
                     tr(L"Vedere, scaricare e inviare file di tutto il computer.",
                        L"See, download and send files of the whole computer."),
                     p.files))
        p.files = !p.files;
    if (ui.toggleRow(id + ".shared", area, tr(L"Cartella condivisa", L"Shared folder"),
                     tr(L"Vedere, scaricare e caricare file solo nella cartella scelta.",
                        L"See, download and upload files in the chosen folder only."),
                     p.shared))
        p.shared = !p.shared;
    if (ui.toggleRow(id + ".clip", area, tr(L"Condividere gli appunti", L"Share the clipboard"), L"", p.clipboard))
        p.clipboard = !p.clipboard;
    return p;
}

// Titles a block inside a settings page.
void section(Ui& ui, Rect& area, std::wstring_view title, std::wstring_view detail = L"") {
    if (area.y > 0) area.takeTop(6);
    ui.c.text(title, area.takeTop(28, 2), {17, Weight::Medium});
    if (!detail.empty()) {
        const float h = ui.c.textHeight(detail, area.w, 12.5f);
        ui.c.text(detail, area.takeTop(h, 8), {12.5f, Weight::Light, kTextDim, Align::Start, Align::Start, true});
    }
}

void note(Ui& ui, Rect& area, std::wstring_view text, Color color = kTextDim) {
    const float h = ui.c.textHeight(text, area.w, 12.5f);
    ui.c.text(text, area.takeTop(h, 10), {12.5f, Weight::Light, color, Align::Start, Align::Start, true});
}

void divider(Ui& ui, Rect& area) {
    area.takeTop(8);
    ui.c.fill(area.takeTop(1, 8), kLine);
}

bool field(Ui& ui, Rect& area, const std::string& id, std::wstring_view title, std::wstring& value,
           TextOptions options, float maxWidth = 460) {
    label(ui.c, area.takeTop(20, 4), title);
    Rect r = area.takeTop(42, 10);
    r.w = std::min(r.w, maxWidth);
    return ui.textInput(id, r, value, options);
}

}  // namespace

void MainWindow::open() {
    WindowOptions o;
    o.title = L"FeliDesk";
    o.width = 1080;
    o.height = 730;
    o.minWidth = 760;
    o.minHeight = 560;
    o.customFrame = true;
    o.titleBar = kTitle;
    create(o);
    loadDrafts();
}

void MainWindow::prefill(const std::string& id) {
    remoteId_ = formatId(id);
    page_ = Page::Home;
    invalidate();
}

void MainWindow::showPage(Page page) {
    page_ = page;
    renaming_.clear();
    confirmDelete_.clear();
    if (page == Page::Settings) loadDrafts();
    invalidate();
}

void MainWindow::loadDrafts() {
    const Settings s = App::get().engine().config().settings();
    deviceName_ = widen(s.deviceName);
    serverInput_ = widen(s.serverUrl);
    keyInput_ = widen(s.serverKey);
    portInput_ = std::to_wstring(s.serverPort);
    publicInput_ = widen(s.serverPublicAddress);
    stunInput_ = widen(s.stunServer);
    turnInput_ = widen(s.turnUrl);
    turnUser_ = widen(s.turnUser);
    turnPassword_ = widen(s.turnPassword);
    draftHost_ = s.hostServer;
    draftRelay_ = s.serverRelay;
    password_.clear();
    password2_.clear();
    passwordError_.clear();
    networkMessage_.clear();
    invitesAt_ = 0;
}

void MainWindow::refresh() {
    Engine& engine = App::get().engine();
    const NetworkState net = engine.network();
    std::string now = engine.temporaryCode() + '|' + std::to_string(static_cast<int>(net.status)) + net.error +
                      net.hostingError + (net.hosting ? "H" : "") + (net.relayRunning ? "R" : "");
    for (const auto& d : engine.config().devices())
        now += d.id + d.displayName() + (d.favorite ? "*" : "") + std::to_string(d.lastConnected);
    for (const auto& t : engine.config().trusted()) now += t.publicKey + std::to_string(t.lastSeen);
    now += '|' + std::to_string(unixSeconds() / 60);  // "5 min ago" labels
    if (now != shown_) {
        shown_ = std::move(now);
        invalidate();
    }
}

void MainWindow::onClose() {
    if (remoteInteraction() && !App::get().engine().config().settings().minimizeToTray) {
        ui_.refuse();  // closing would quit the program
        return;
    }
    if (App::get().engine().config().settings().minimizeToTray) {
        hide();
        if (!trayHintShown_) {
            trayHintShown_ = true;
#ifdef _WIN32
            App::get().notify(L"FeliDesk",
                              tr(L"FeliDesk resta attivo nell'area di notifica.",
                                 L"FeliDesk keeps running in the notification area."));
#else
            App::get().notify(
                L"FeliDesk",
                App::get().trayShown()
                    ? tr(L"FeliDesk resta attivo nell'area di notifica.", L"FeliDesk keeps running in the notification area.")
                    : tr(L"FeliDesk resta attivo in background: per riaprire la finestra avvia di nuovo FeliDesk.",
                         L"FeliDesk keeps running in the background: start FeliDesk again to reopen the window."));
#endif
        }
        return;
    }
    App::get().quit();
}

LRESULT MainWindow::handle(UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_ESCAPE) {
        if (!news_.empty() && !remoteInteraction())
            closeNews();
        else if (offer_ && !remoteInteraction())
            closeOffer();
        renaming_.clear();
        confirmDelete_.clear();
    }
    return Window::handle(m, w, l);
}

void MainWindow::draw(Ui& ui) {
    Rect all = clientRect();
    titleBar(ui, all.takeTop(kTitle));
    const Rect below = all;
    const bool dialog = !news_.empty() || offer_;
    if (dialog) ui.setModal(below);  // what lies behind waits
    Rect content = all.inset(kPad, 0);
    content.h -= kPad;
    // on large screens the content stays compact and centred instead of stretching
    if (content.w > 1500) content = content.inset((content.w - 1500) / 2, 0);
    if (page_ == Page::Home && content.h > 760) {
        content.y += (content.h - 760) / 2;
        content.h = 760;
    }
    switch (page_) {
        case Page::Home: home(ui, content); break;
        case Page::Devices: devices(ui, content); break;
        case Page::Settings: settings(ui, content); break;
    }
    if (dialog) {
        ui.c.fill(below, Color(0x0C0709, 0.64f));  // pure black here leaves specks on some GPUs
        ui.enterPopup();
        if (!news_.empty())
            newsDialog(ui, below);
        else
            offerDialog(ui, below);
        ui.leavePopup();
    }
    if (!toast_.empty()) {
        if (steadyMs() < toastUntil_) {
            const float w = ui.c.textWidth(toast_, 13.5f, Weight::Medium) + 40;
            const Rect r{(clientRect().w - w) / 2, clientRect().h - 62, w, 42};
            ui.c.fill(r, Color(kWhite, 0.96f), 21);
            ui.c.text(toast_, r, {13.5f, Weight::Medium, Color(kInk), Align::Center});
            ui.animate();
        } else {
            toast_.clear();
        }
    }
}

void MainWindow::titleBar(Ui& ui, const Rect& bar) {
    Canvas& c = ui.c;
    logo(c, bar.x + kPad + 2, bar.cy());
    c.text(L"FELIDESK", {bar.x + kPad + 46, bar.y, 120, bar.h}, {16, Weight::SemiBold, kText, Align::Start, Align::Center, false, 1.2f});

    const std::wstring names[] = {tr(L"Home", L"Home"), tr(L"Dispositivi", L"Devices"),
                                  tr(L"Impostazioni", L"Settings")};
    float widths[3], total = 0;
    for (int i = 0; i < 3; ++i) {
        widths[i] = c.textWidth(names[i], 13.5f, Weight::Medium) + 36;
        total += widths[i] + 4;
    }
    // centred, but never colliding with the logo or the window buttons
    float x = std::clamp(bar.cx() - total / 2, 200.0f, std::max(200.0f, bar.w - 140 - total));
    for (int i = 0; i < 3; ++i) {
        const Rect r{x, bar.cy() - 19, widths[i], 38};
        const bool selected = static_cast<int>(page_) == i;
        if (ui.clicked("nav" + std::to_string(i), r) && !selected) {
            const Page p = static_cast<Page>(i);
            const bool remote = ui.in.remote;
            ui.defer([this, p, remote] {
                // the network page shows the server key: it never opens on a remote click
                if (remote && p == Page::Settings && section_ == 2) section_ = 0;
                showPage(p);
            });
        }
        if (selected)
            c.fill(r, Color(kWhite, 0.96f), 19);
        else if (ui.hovered(r))
            c.fill(r, kChip, 19);
        c.text(names[i], r, {13.5f, Weight::Medium, selected ? Color(kInk) : kTextSoft, Align::Center});
        x += widths[i] + 4;
    }
    windowButtons(ui, bar, true, true);
}

// ------------------------------------------------------------------ home

float MainWindow::thisComputerHeight(float width) const { return width < 540 ? 292.0f : 206.0f; }
float MainWindow::connectHeight() const {
    return (method_ ? 272.0f : 220.0f) + (connectError_.empty() ? 0.0f : 30.0f);
}

void MainWindow::home(Ui& ui, Rect area) {
    Engine& engine = App::get().engine();
    const bool setup = engine.network().status == net::ServerStatus::NotConfigured &&
                       !engine.config().settings().hostServer;
    const bool wide = area.w >= 940;
    const float bannerH = setup ? (area.w < 900 ? 160.0f : 116.0f) : 0.0f;
    const float leftW = wide ? std::clamp(area.w * 0.57f, 540.0f, 700.0f) : area.w;
    const float heroH = thisComputerHeight(leftW), connectH = connectHeight();
    const float listH = 360;
    const float columnH = heroH + kGap + connectH;
    const update::State newer = App::get().updater().snapshot().state;
    const bool offer = newer == update::State::Available || newer == update::State::Downloading ||
                       newer == update::State::Installing;
    const float offerH = offer ? 72.0f : 0.0f;
    const float needed =
        (offer ? offerH + kGap : 0) + (setup ? bannerH + kGap : 0) + columnH + (wide ? 0 : kGap + listH);

    const float offset = ui.beginScroll("home", area);
    const float gutter = needed > area.h + 0.5f ? 10.0f : 0.0f;  // room for the scroll bar
    Rect body{area.x, area.y - offset, area.w - gutter, std::max(area.h, needed)};
    if (offer) updateBanner(ui, body.takeTop(offerH, kGap));
    if (setup) setupBanner(ui, body.takeTop(bannerH, kGap));
    Rect left = wide ? body.takeLeft(leftW, kGap) : body;
    // in the two column layout both cards grow so that the columns end level
    const float spare = wide ? std::max(0.0f, left.h - columnH) : 0.0f;
    const float heroExtra = std::min(spare * 0.4f, 90.0f);
    thisComputer(ui, left.takeTop(heroH + heroExtra, kGap));
    connectCard(ui, left.takeTop(connectH + spare - heroExtra, kGap));
    if (wide)
        deviceList(ui, body);
    else
        deviceList(ui, left.takeTop(std::max(listH, left.h)));
    ui.endScroll(needed);
}

void MainWindow::setupBanner(Ui& ui, const Rect& r) {
    Canvas& c = ui.c;
    c.fill(r, Color(kBlue, 0.16f), 26);
    c.stroke(r, Color(kBlue, 0.65f), 26, 1.2f, true);
    Rect inner = r.inset(22, 16);
    const bool stacked = r.w < 860;
    Rect text = stacked ? inner.takeTop(70, 8) : inner.takeLeft(inner.w * 0.42f, 16);
    c.text(tr(L"Un ultimo passo: il server", L"One last step: the server"), text.takeTop(28, 2),
           {17, Weight::SemiBold});
    c.text(tr(L"Per trovarvi tramite ID serve un server di rendezvous: ospitalo qui oppure usa l'invito del tuo "
              L"amico.",
              L"To find each other by ID you need a rendezvous server: host it here or use your friend's invite."),
           text, {12.5f, Weight::Light, kTextSoft, Align::Start, Align::Start, true});
    Rect row{inner.x, inner.cy() - 21, inner.w, 42};
    const std::wstring host = tr(L"Ospita su questo PC", L"Host on this PC");
    const float hostW = ui.buttonWidth(host, false, 42);
    if (ui.button("setup.host", row.takeLeft(hostW, 12), host, ButtonKind::Primary)) {
        ui.defer([this] {
            App::get().engine().config().update([](Settings& s) { s.hostServer = true; });
            App::get().engine().applySettings();
            loadDrafts();
            section_ = 2;
            page_ = Page::Settings;
            invalidate();
        });
    }
    const std::wstring use = tr(L"Usa invito", L"Use invite");
    const float useW = ui.buttonWidth(use, false, 42);
    const Rect useButton = row.takeRight(useW, 8);
    TextOptions o;
    o.placeholder = tr(L"Incolla qui felidesk://…", L"Paste felidesk://… here");
    o.size = 13.5f;
    const bool enter = ui.textInput("setup.invite", row, invite_, o);
    if (ui.button("setup.use", useButton, use, ButtonKind::Light, nullptr, !invite_.empty()) || enter)
        ui.defer([this] { useInvite(invite_); });
}

namespace {
std::wstring updateErrorText(const std::string& e) {
    if (e == "network") return tr(L"GitHub non raggiungibile. Riprova più tardi.", L"GitHub cannot be reached.");
    if (e == "access") return tr(L"Nessuna versione pubblicata da vedere.", L"No published release to be seen.");
    if (e == "limit")
        return tr(L"Troppe richieste a GitHub da questa rete. Riprova tra un'ora.",
                  L"Too many requests to GitHub from this network. Try again in an hour.");
    if (e == "signature")
        return tr(L"File rifiutato: la firma non corrisponde. Non è stato installato nulla.",
                  L"File refused: the signature does not match. Nothing was installed.");
    if (e == "write") return tr(L"Impossibile salvare il file scaricato.", L"Cannot save the download.");
    if (e == "launch") return tr(L"Impossibile avviare l'installazione.", L"Cannot start the setup.");
    return {};
}
}  // namespace

void MainWindow::requestUpdate() {
    Engine& engine = App::get().engine();
    bool busy = engine.hostSession() != nullptr;
    for (const auto& v : engine.viewers()) busy = busy || v->snapshot().state != ViewerState::Ended;
    if (busy && steadyMs() > updateConfirmUntil_) {
        updateConfirmUntil_ = steadyMs() + 6000;
        toast(tr(L"C'è una sessione in corso e verrà chiusa: premi ancora per aggiornare",
                 L"A session is running and will be closed: press again to update"));
        invalidate();
        return;
    }
    App::get().updater().install();
}

void MainWindow::updateBanner(Ui& ui, const Rect& r) {
    Canvas& c = ui.c;
    const update::Snapshot s = App::get().updater().snapshot();
    c.fill(r, Color(kBlue, 0.16f), 26);
    c.stroke(r, Color(kBlue, 0.65f), 26, 1.2f, true);
    Rect inner = r.inset(22, 14);
    const std::wstring go = tr(L"Aggiorna", L"Update");
    const Rect button = inner.takeRight(ui.buttonWidth(go, true, 40) + 12, 16);
    const std::wstring title = tr(L"Nuova versione di FeliDesk: ", L"New FeliDesk version: ") + widen(s.latest);
    std::wstring detail = updateErrorText(s.error);
    if (s.state == update::State::Downloading)
        detail = tr(L"Scaricamento… ", L"Downloading… ") + std::to_wstring(s.percent) + L"%";
    else if (s.state == update::State::Installing)
        detail = tr(L"Installazione in corso: FeliDesk si riavvia.", L"Installing: FeliDesk will restart.");
    else if (detail.empty())
        detail = tr(L"ID e impostazioni restano. FeliDesk si riavvia.", L"ID and settings are kept. FeliDesk restarts.");
    c.text(title, inner.takeTop(22, 2), {15.5f, Weight::SemiBold});
    c.text(detail, inner, {12.5f, Weight::Light, kTextSoft});
    if (ui.button("update.banner", {button.x, button.cy() - 20, button.w, 40}, go, ButtonKind::Primary,
                  icon::kDownload, s.state == update::State::Available))
        ui.defer([this] { requestUpdate(); });
}

void MainWindow::showNews(std::vector<const ReleaseNotes*> news) {
    news_ = std::move(news);
    ui_.clearFocus();
    invalidate();
}

void MainWindow::offerUpdate() {
    offer_ = true;
    offerNever_ = false;
    ui_.clearFocus();
    invalidate();
}

void MainWindow::closeNews() {
    news_.clear();
    App::get().engine().config().update([](Settings& s) { s.seenVersion = FD_VERSION_STRING; });
    invalidate();
}

void MainWindow::closeOffer() {
    offer_ = false;
    if (offerNever_) App::get().engine().config().update([](Settings& s) { s.updatePopup = false; });
    invalidate();
}

// Version by version: what was added, fixed and removed.
void MainWindow::newsDialog(Ui& ui, const Rect& area) {
    Canvas& c = ui.c;
    const float w = std::min(600.0f, area.w - 40), h = std::min(560.0f, area.h - 32);
    const Rect card{area.cx() - w / 2, area.cy() - h / 2, w, h};
    c.fill(card, Color(kPanel, 0.99f), 26);
    c.stroke(card, kLineStrong, 26);
    Rect in = card.inset(26, 22);
    c.text(tr(L"Novità di FeliDesk", L"What's new in FeliDesk"), in.takeTop(30, 14), {21, Weight::SemiBold});
    Rect foot = in.takeBottom(42, 16);
    const float offset = ui.beginScroll("news.list", in);
    float y = in.y - offset;
    auto line = [&](const std::wstring& text, float x, float size, Weight weight, Color colour, float gap) {
        const float width = in.w - 14 - x;
        const float height = c.textHeight(text, width, size, weight);
        c.text(text, {in.x + x, y, width, height}, {size, weight, colour, Align::Start, Align::Start, true});
        y += height + gap;
    };
    for (const ReleaseNotes* n : news_) {
        line(tr(L"Versione ", L"Version ") + widen(n->version), 0, 16, Weight::SemiBold, kText, 8);
        auto group = [&](const std::wstring& title, uint32_t colour, const std::vector<Change>& changes) {
            if (changes.empty()) return;
            c.circle(in.x + 4, y + 8.5f, 4, Color(colour));
            line(title, 16, 12.5f, Weight::Medium, kText, 5);
            for (const Change& change : changes) {
                c.circle(in.x + 20, y + 9, 1.6f, kTextDim);
                line(tr(change.it, change.en), 30, 12.5f, Weight::Light, kTextSoft, 4);
            }
            y += 5;
        };
        group(tr(L"Aggiunte", L"Added"), kSuccess, n->added);
        group(tr(L"Correzioni", L"Fixed"), kBlue, n->fixed);
        group(tr(L"Rimozioni", L"Removed"), kDanger, n->removed);
        y += 12;
    }
    ui.endScroll(y + offset - in.y);
    const std::wstring close = tr(L"Chiudi", L"Close");
    if (ui.button("news.close", foot.takeRight(ui.buttonWidth(close, false, 42) + 30), close, ButtonKind::Primary))
        ui.defer([this] { closeNews(); });
}

void MainWindow::offerDialog(Ui& ui, const Rect& area) {
    using update::State;
    Canvas& c = ui.c;
    const update::Snapshot s = App::get().updater().snapshot();
    const float w = std::min(480.0f, area.w - 40), h = 248;
    const Rect card{area.cx() - w / 2, area.cy() - h / 2, w, h};
    c.fill(card, Color(kPanel, 0.99f), 26);
    c.stroke(card, kLineStrong, 26);
    Rect in = card.inset(26, 22);
    c.logo({in.x, in.y, 40, 40});
    Rect head = in.takeTop(40, 14);
    head.takeLeft(52);
    c.text(tr(L"È disponibile FeliDesk ", L"Available: FeliDesk ") + widen(s.latest), head, {19, Weight::SemiBold});
    std::wstring detail = updateErrorText(s.error);
    if (s.state == State::Downloading)
        detail = tr(L"Scaricamento… ", L"Downloading… ") + std::to_wstring(s.percent) + L"%";
    else if (s.state == State::Installing)
        detail = tr(L"Installazione in corso: FeliDesk si riavvia.", L"Installing: FeliDesk will restart.");
    else if (detail.empty())
        detail = tr(L"Vuoi aggiornare adesso? ID e impostazioni restano e FeliDesk si riavvia.",
                    L"Update now? ID and settings are kept and FeliDesk restarts.");
    c.text(detail, in.takeTop(44, 10), {13, Weight::Light, kTextSoft, Align::Start, Align::Start, true});
    if (ui.checkbox("offer.never", in.takeTop(26, 18), tr(L"Non mostrare più", L"Do not show again"), offerNever_)) {
        offerNever_ = !offerNever_;
        invalidate();
    }
    Rect row = in.takeTop(42);
    const std::wstring go = tr(L"Aggiorna", L"Update"), later = tr(L"Non ora", L"Not now");
    if (ui.button("offer.update", row.takeRight(ui.buttonWidth(go, false, 42) + 30, 10), go, ButtonKind::Primary,
                  nullptr, s.state == State::Available))
        ui.defer([this] {
            if (offerNever_) App::get().engine().config().update([](Settings& v) { v.updatePopup = false; });
            requestUpdate();  // asks for a second click while a session runs
        });
    if (ui.button("offer.later", row.takeRight(ui.buttonWidth(later, false, 42) + 10), later, ButtonKind::Ghost))
        ui.defer([this] { closeOffer(); });
}

void MainWindow::updates(Ui& ui, Rect& area) {
    using update::State;
    update::Updater& updater = App::get().updater();
    const update::Snapshot s = updater.snapshot();
    section(ui, area, tr(L"Aggiornamenti", L"Updates"));
    std::wstring status;
    switch (s.state) {
        case State::Unavailable:
#ifndef _WIN32
            status = tr(L"Gli aggiornamenti automatici sono nell'AppImage.",
                        L"Automatic updates are part of the AppImage.");
#else
            status = App::get().options().portable
                         ? tr(L"Gli aggiornamenti automatici sono nella versione installata.",
                              L"Automatic updates are part of the installed edition.")
                         : tr(L"Aggiornamenti non disponibili in questa copia.", L"Updates are off in this copy.");
#endif
            break;
        case State::Checking: status = tr(L"Controllo in corso…", L"Checking…"); break;
        case State::UpToDate: status = tr(L"Nessuna versione più nuova.", L"No newer version."); break;
        case State::Available:
            status = tr(L"È disponibile la versione ", L"Version available: ") + widen(s.latest);
            break;
        case State::Downloading:
            status = tr(L"Scaricamento… ", L"Downloading… ") + std::to_wstring(s.percent) + L"%";
            break;
        case State::Installing:
            status = tr(L"Installazione in corso: FeliDesk si riavvia.", L"Installing: FeliDesk will restart.");
            break;
    }
    note(ui, area, status, kTextSoft);
    if (s.state != State::Unavailable) {
        const bool ask = App::get().engine().config().settings().updatePopup;
        if (ui.toggleRow("update.popup", area, tr(L"Chiedi all'avvio se aggiornare", L"Ask to update at start-up"),
                         L"", ask))
            App::get().engine().config().update([&](Settings& v) { v.updatePopup = !ask; });
    }
    if (const std::wstring problem = updateErrorText(s.error); !problem.empty())
        note(ui, area, problem, Color(0xFF9A9E));
    if (s.state == State::Unavailable) return;
    Rect row = area.takeTop(40, 8);
    auto action = [&](const char* id, const std::wstring& text, ButtonKind kind) {
        return ui.button(id, row.takeLeft(ui.buttonWidth(text, false, 40), 10), text, kind);
    };
    if (s.state == State::Available && action("update.install", tr(L"Aggiorna", L"Update"), ButtonKind::Primary))
        ui.defer([this] { requestUpdate(); });
    if ((s.state == State::Available || s.state == State::UpToDate) &&
        action("update.check", tr(L"Controlla ora", L"Check now"), ButtonKind::Ghost))
        updater.check();
}

void MainWindow::useInvite(const std::wstring& text) {
    auto invite = net::parseInvite(narrow(text));
    if (!invite) {
        toast(tr(L"Invito non valido", L"Invalid invite"));
        invalidate();
        return;
    }
    App::get().engine().config().update([&](Settings& s) {
        s.hostServer = false;
        s.serverUrl = invite->url;
        s.serverKey = invite->key;
    });
    App::get().engine().applySettings();
    invite_.clear();
    inviteInput_.clear();
    loadDrafts();
    toast(tr(L"Invito applicato", L"Invite applied"));
    invalidate();
}

void MainWindow::thisComputer(Ui& ui, const Rect& r) {
    Canvas& c = ui.c;
    Engine& engine = App::get().engine();
    const Settings settings = engine.config().settings();
    const NetworkState net = engine.network();
    ui.card(r);
    Rect inner = r.inset(24, 20);
    Rect head = inner.takeTop(36, 14);

    std::wstring status;
    uint32_t dot = kWarning;
    if (net.status == net::ServerStatus::Online) {
        status = settings.allowIncoming ? tr(L"Pronto a ricevere", L"Ready to receive")
                                        : tr(L"Solo in uscita", L"Outgoing only");
        dot = settings.allowIncoming ? kSuccess : kWarning;
    } else if (net.status == net::ServerStatus::Connecting) {
        status = tr(L"Collegamento…", L"Connecting…");
    } else if (net.status == net::ServerStatus::Offline) {
        status = net.error == "key" ? tr(L"Chiave errata", L"Wrong key") : tr(L"Server assente", L"Server offline");
        dot = kDanger;
    } else {
        status = tr(L"Da configurare", L"Not set up");
    }
    if (!net.hostingError.empty()) {
        status = tr(L"Porta del server occupata", L"Server port busy");
        dot = kDanger;
    }
    const float sw = c.textWidth(status, 12.5f, Weight::Medium) + 40;
    const Rect chip = head.takeRight(sw, 10);
    if (ui.button("home.status", {chip.x, chip.cy() - 16, chip.w, 32}, L"", ButtonKind::Ghost))
        ui.defer([this] {
            section_ = 2;
            showPage(Page::Settings);
        });
    c.circle(chip.x + 17, chip.cy(), 4.5f, Color(dot));
    c.text(status, {chip.x + 28, chip.y, chip.w - 32, chip.h}, {12.5f, Weight::Medium});
    if (net.status == net::ServerStatus::Offline && ui.hovered(chip)) ui.tooltip(chip, serverErrorText(net.error));

    heading(c, head, widen(settings.deviceName), tr(L"questo computer", L"this computer"));

    const bool stacked = r.w < 540;
    const float extra = std::max(0.0f, r.h - thisComputerHeight(r.w));
    inner.takeTop(extra / 2);
    Rect idArea = stacked ? inner.takeTop(80, 6) : inner.takeLeft(inner.w * 0.56f, 12);
    if (!stacked) idArea.h = 80;
    label(c, idArea.takeTop(20, 4), tr(L"Il tuo ID", L"Your ID"));
    {
        Rect row = idArea.takeTop(48);
        const std::wstring id = formatId(engine.myId());
        const float w = std::min(c.textWidth(id, 38, Weight::Medium, 0.5f) + 12, row.w - 46);
        c.text(id, row.takeLeft(w, 8), {38, Weight::Medium});
        if (ui.iconButton("home.copyid", {row.x, row.cy() - 18, 36, 36}, icon::kCopy,
                          tr(L"Copia ID", L"Copy ID"))) {
            App::copyText(id);
            toast(tr(L"ID copiato", L"ID copied"));
        }
    }
    Rect codeArea = stacked ? inner.takeTop(80, 0) : inner;
    codeArea.h = 80;
    if (!stacked) c.fill({codeArea.x - 12, codeArea.y + 8, 1, 62}, kLine);
    label(c, codeArea.takeTop(20, 4), tr(L"Codice temporaneo", L"Temporary code"));
    {
        Rect row = codeArea.takeTop(48);
        const std::wstring code = formatCode(engine.temporaryCode());
        // a code of wide letters is written smaller rather than cut short: it has to be read out whole
        const float room = row.w - 84;
        float size = 30;
        const float full = c.textWidth(code, size, Weight::Light, 1.5f);
        if (full > room) size = std::max(16.0f, std::floor(size * (room - 2) / full * 2) / 2);
        const float w = std::min(c.textWidth(code, size, Weight::Light, 1.5f) + 18, room);
        c.text(code, row.takeLeft(w, 8), {size, Weight::Light, kText, Align::Start, Align::Center, false, 1.5f});
        if (ui.iconButton("home.copycode", {row.x, row.cy() - 18, 36, 36}, icon::kCopy,
                          tr(L"Copia codice", L"Copy code"))) {
            App::copyText(code);
            toast(tr(L"Codice copiato", L"Code copied"));
        }
        if (ui.iconButton("home.newcode", {row.x + 42, row.cy() - 18, 36, 36}, icon::kRefresh,
                          tr(L"Genera un nuovo codice", L"New code")))
            engine.renewCode();
    }
    Rect foot{r.x + 24, r.bottom() - 40, r.w - 48, 24};
    std::wstring footer;
    Color footerColor = kTextDim;
    bool wayland = false;
#ifndef _WIN32
    wayland = x11::underWayland() && !fd::wayland::controlSupported();
#endif
    if (wayland) {
        footer = tr(L"Wayland: per farti controllare serve una sessione X11.",
                    L"Wayland: being controlled needs an X11 session.");
        footerColor = Color(0xF2A33A);
    } else if (!settings.allowIncoming)
        footer = tr(L"Le connessioni in entrata sono disattivate nelle impostazioni di sicurezza.",
                    L"Incoming connections are turned off in the security settings.");
    else if (settings.codeSkipsApproval)
        footer = tr(L"Chi conosce il codice entra senza chiedere conferma.",
                    L"Anyone with the code gets in without asking you.");
    else
        footer = tr(L"Ogni richiesta attende la tua conferma.", L"Every request waits for your approval.");
    if (net.hosting && net.status == net::ServerStatus::Online) {
        const std::wstring copy = tr(L"Copia invito", L"Copy invite");
        const float w = ui.buttonWidth(copy, true, 32);
        if (ui.button("home.invite", foot.takeRight(w, 10).inset(0, -4), copy, ButtonKind::Subtle, icon::kLink)) {
            const auto links = engine.inviteLinks();
            if (!links.empty()) {
                App::copyText(widen(links.front()));
                toast(tr(L"Invito copiato: invialo solo al tuo amico", L"Invite copied: send it only to your friend"));
            }
        }
    }
    c.fill({r.x + 24, r.bottom() - 54, r.w - 48, 1}, kLine);
    c.text(footer, foot, {12.5f, Weight::Light, footerColor});
}

void MainWindow::startConnection() {
    ConnectRequest request;
    request.id = digitsOf(remoteId_);
    for (wchar_t ch : remoteId_)
        if (ch != L' ' && !(ch >= L'0' && ch <= L'9')) request.id += 'x';
    request.method = method_ == 1 ? AuthMethod::Code : method_ == 2 ? AuthMethod::Password : AuthMethod::Ask;
    request.secret = method_ ? narrow(secret_) : std::string();
    request.viewOnly = viewOnly_;
    connectError_.clear();
    if (method_ && secret_.empty()) {
        connectError_ = method_ == 1 ? tr(L"Inserisci il codice temporaneo.", L"Enter the temporary code.")
                                     : tr(L"Inserisci la password.", L"Enter the password.");
    } else {
        const std::string error = App::get().connect(request);
        if (error.empty())
            secret_.clear();
        else
            connectError_ = connectErrorText(error);
    }
    invalidate();
}

void MainWindow::connectCard(Ui& ui, const Rect& r) {
    Canvas& c = ui.c;
    ui.card(r);
    Rect inner = r.inset(24, 18);
    inner.takeTop(std::max(0.0f, r.h - connectHeight()) / 2);
    heading(c, inner.takeTop(30, 12), tr(L"Connetti", L"Connect"),
            tr(L"a un computer remoto", L"to a remote computer"));
    TextOptions id;
    id.placeholder = tr(L"ID remoto (9 cifre)", L"Remote ID (9 digits)");
    id.digitsOnly = true;
    id.maxLength = 11;
    id.size = 21;
    id.spacing = 0;
    Rect row = inner.takeTop(52, 12);
    const std::wstring go = tr(L"Connetti", L"Connect");
    const float goW = ui.buttonWidth(go, true, 52) + 6;
    const Rect button = row.takeRight(goW, 10);
    bool enter = ui.textInput("home.remote", row, remoteId_, id);
    const bool connect = ui.button("home.connect", button, go, ButtonKind::Primary, icon::kArrowUpRight,
                                   !remoteId_.empty());

    const std::vector<std::wstring> methods = {tr(L"Chiedi conferma", L"Ask to join"), tr(L"Codice", L"Code"),
                                               tr(L"Password", L"Password")};
    Rect methodRow = inner.takeTop(40, 12);
    methodRow.w = std::min(methodRow.w, 400.0f);
    const int method = ui.segmented("home.method", methodRow, methods, method_);
    if (method != method_) {
        method_ = method;
        secret_.clear();
        connectError_.clear();
        if (method_) ui.focus("home.secret");
        invalidate();
    }
    if (method_) {
        TextOptions s;
        s.placeholder = method_ == 1 ? tr(L"Codice a 6 caratteri", L"6 character code")
                                     : tr(L"Password di accesso non presidiato", L"Unattended access password");
        s.password = method_ == 2;
        s.uppercase = method_ == 1;
        s.maxLength = method_ == 1 ? 8 : 128;
        s.size = 16;
        Rect secretRow = inner.takeTop(42, 10);
        secretRow.w = std::min(secretRow.w, 400.0f);
        enter = ui.textInput("home.secret", secretRow, secret_, s) || enter;
    }
    Rect options = inner.takeTop(30, 6);
    if (ui.checkbox("home.viewonly", {options.x, options.y, std::min(options.w, 360.0f), options.h},
                    tr(L"Solo visualizzazione (non controllare il PC)", L"View only (do not control the PC)"),
                    viewOnly_))
        viewOnly_ = !viewOnly_;
    if (!connectError_.empty())
        c.text(connectError_, inner.takeTop(24), {13, Weight::Regular, Color(0xFF9A9E)});
    if (connect || (enter && !remoteId_.empty())) ui.defer([this] { startConnection(); });
}

void MainWindow::deviceList(Ui& ui, const Rect& r) {
    Canvas& c = ui.c;
    Engine& engine = App::get().engine();
    ui.card(r);
    Rect inner = r.inset(18, 18);
    Rect head = inner.takeTop(40, 10);
    const std::vector<std::wstring> filters = {tr(L"Recenti", L"Recent"), tr(L"Preferiti", L"Favourites")};
    const Rect seg = head.takeRight(std::min(210.0f, head.w * 0.62f), 8);
    const int f = ui.segmented("home.filter", seg, filters, filter_);
    if (f != filter_) {
        filter_ = f;
        invalidate();
    }
    c.text(tr(L"Computer", L"Computers"), {head.x + 6, head.y, head.w - 6, head.h}, {18, Weight::Medium});

    auto list = engine.config().devices();
    std::stable_sort(list.begin(), list.end(),
                     [](const auto& a, const auto& b) { return a.lastConnected > b.lastConnected; });
    if (filter_ == 1) std::erase_if(list, [](const auto& d) { return !d.favorite; });
    if (list.empty()) {
        const Rect box = inner.inset(4);
        c.stroke(box, Color(kBlue, 0.45f), 20, 1, true);
        c.path(icon::kMonitor, {box.cx() - 18, box.cy() - 52, 36, 36}, kTextDim, 1.4f);
        c.text(filter_ == 1 ? tr(L"Nessun preferito. Tocca la stella accanto a un computer.",
                                 L"No favourites yet. Tap the star next to a computer.")
                            : tr(L"I computer a cui ti colleghi compariranno qui.",
                                 L"Computers you connect to will show up here."),
               {box.x + 20, box.cy() - 6, box.w - 40, 60},
               {13, Weight::Light, kTextDim, Align::Center, Align::Start, true});
        return;
    }
    const float offset = ui.beginScroll("home.list", inner);
    float y = inner.y - offset;
    for (const DeviceEntry& d : list) {
        const Rect row{inner.x, y, inner.w - 6, 62};
        y += 66;
        if (row.bottom() < inner.y || row.y > inner.bottom()) continue;
        const std::string key = "home.dev." + d.id;
        Rect parts = row.inset(10, 0);
        const Rect go = parts.takeRight(36, 8);
        const Rect star = parts.takeRight(36, 8);
        const bool hover = ui.hovered(row);
        if (ui.clicked(key, parts)) {
            remoteId_ = formatId(d.id);
            ui.focus("home.remote");
            invalidate();
        }
        c.fill(row, hover ? kChip : Color(kWhite, 0.025f), 31);
        avatar(c, parts.x + 19, row.cy(), d.displayName());
        c.text(widen(d.displayName()), {parts.x + 50, row.y + 10, parts.w - 50, 22}, {14.5f, Weight::Medium});
        c.text(formatId(d.id) + L"  ·  " + formatWhen(d.lastConnected),
               {parts.x + 50, row.y + 33, parts.w - 50, 18}, {12, Weight::Light, kTextDim});
        const Rect starRect{star.x, row.cy() - 18, 36, 36};
        if (ui.iconButton(key + ".star", starRect, icon::kStar,
                          d.favorite ? tr(L"Togli dai preferiti", L"Remove favourite")
                                     : tr(L"Aggiungi ai preferiti", L"Add to favourites"),
                          d.favorite ? ButtonKind::Light : ButtonKind::Ghost))
            engine.config().setFavorite(d.id, !d.favorite), invalidate();
        if (ui.iconButton(key + ".go", {go.x, row.cy() - 18, 36, 36}, icon::kArrowUpRight,
                          tr(L"Connetti", L"Connect"), ButtonKind::Primary)) {
            const std::string id = d.id;
            ui.defer([this, id] {
                remoteId_ = formatId(id);
                startConnection();
            });
        }
    }
    ui.endScroll(list.size() * 66.0f);
}

// ------------------------------------------------------------------ devices

void MainWindow::devices(Ui& ui, Rect area) {
    Canvas& c = ui.c;
    Engine& engine = App::get().engine();
    auto list = engine.config().devices();
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
        if (a.favorite != b.favorite) return a.favorite;
        return a.lastConnected > b.lastConnected;
    });
    if (filter_ == 1) std::erase_if(list, [](const auto& d) { return !d.favorite; });
    const auto trusted = engine.config().trusted();
    const bool unattended = engine.config().settings().unattendedEnabled;

    const float offset = ui.beginScroll("devices", area);
    float y = area.y - offset;
    const float listH = 86 + std::max<size_t>(1, list.size()) * 76.0f;
    const float total = listH + kGap + 108 + std::max<size_t>(1, trusted.size()) * 70.0f;
    const float width = area.w - (total > area.h + 0.5f ? 10.0f : 0.0f);
    Rect card{area.x, y, width, listH};
    ui.card(card);
    Rect inner = card.inset(20, 18);
    Rect head = inner.takeTop(40, 14);
    const Rect seg = head.takeRight(220, 0);
    const std::vector<std::wstring> filters = {tr(L"Tutti", L"All"), tr(L"Preferiti", L"Favourites")};
    const int f = ui.segmented("devices.filter", seg, filters, filter_);
    if (f != filter_) {
        filter_ = f;
        invalidate();
    }
    heading(c, head, tr(L"Dispositivi", L"Devices"), tr(L"salvati", L"saved"));
    if (list.empty())
        c.text(tr(L"Nessun dispositivo. Dopo la prima connessione lo troverai qui.",
                  L"No devices yet. They appear here after the first connection."),
               inner.takeTop(60), {13.5f, Weight::Light, kTextDim});
    for (const DeviceEntry& d : list) {
        Rect row = inner.takeTop(70, 6);
        const std::string key = "dev." + d.id;
        c.fill(row, ui.hovered(row) ? kChip : Color(kWhite, 0.025f), 35);
        Rect parts = row.inset(14, 0);
        avatar(c, parts.takeLeft(38, 12).cx(), row.cy(), d.displayName());
        auto button = [&](const char* id, const char* iconPath, std::wstring_view tip, ButtonKind kind) {
            const Rect slot = parts.takeRight(36, 8);
            return ui.iconButton(key + id, {slot.x, row.cy() - 18, 36, 36}, iconPath, tip, kind);
        };
        if (renaming_ == d.id) {
            const bool cancel = button(".cancel", icon::kClose, tr(L"Annulla", L"Cancel"), ButtonKind::Ghost);
            const bool ok = button(".ok", icon::kCheck, tr(L"Salva nome", L"Save name"), ButtonKind::Primary);
            TextOptions o;
            o.placeholder = widen(d.name);
            o.maxLength = 48;
            const bool enter = ui.textInput(key + ".alias", {parts.x, row.cy() - 21, std::min(parts.w, 340.0f), 42},
                                            alias_, o);
            if (ok || enter) {
                engine.config().setAlias(d.id, narrow(alias_));
                renaming_.clear();
                invalidate();
            } else if (cancel) {
                renaming_.clear();
                invalidate();
            }
            continue;
        }
        if (confirmDelete_ == d.id) {
            const bool cancel = button(".keep", icon::kClose, tr(L"Annulla", L"Cancel"), ButtonKind::Ghost);
            const std::wstring text = tr(L"Elimina", L"Delete");
            const float w = ui.buttonWidth(text, false, 36);
            const Rect slot = parts.takeRight(w, 8);
            if (ui.button(key + ".confirm", {slot.x, row.cy() - 18, w, 36}, text, ButtonKind::Danger)) {
                engine.config().removeDevice(d.id);
                confirmDelete_.clear();
                invalidate();
            }
            if (cancel) {
                confirmDelete_.clear();
                invalidate();
            }
        } else {
            if (button(".delete", icon::kTrash, tr(L"Elimina dall'elenco", L"Remove from list"), ButtonKind::Ghost)) {
                confirmDelete_ = d.id;
                invalidate();
            }
            if (button(".rename", icon::kEdit, tr(L"Rinomina", L"Rename"), ButtonKind::Ghost)) {
                renaming_ = d.id;
                alias_ = widen(d.alias.empty() ? d.name : d.alias);
                ui.focus(key + ".alias");
                invalidate();
            }
            if (button(".star", icon::kStar,
                       d.favorite ? tr(L"Togli dai preferiti", L"Remove favourite")
                                  : tr(L"Aggiungi ai preferiti", L"Add to favourites"),
                       d.favorite ? ButtonKind::Light : ButtonKind::Ghost))
                engine.config().setFavorite(d.id, !d.favorite), invalidate();
        }
        const std::wstring connect = tr(L"Connetti", L"Connect");
        const float cw = ui.buttonWidth(connect, false, 36);
        const Rect slot = parts.takeRight(cw, 14);
        if (ui.button(key + ".go", {slot.x, row.cy() - 18, cw, 36}, connect, ButtonKind::Primary)) {
            const std::string id = d.id;
            ui.defer([this, id] {
                remoteId_ = formatId(id);
                method_ = 0;
                showPage(Page::Home);
                startConnection();
            });
        }
        const bool twoColumns = parts.w > 520;
        Rect names = twoColumns ? parts.takeLeft(parts.w * 0.5f, 12) : parts;
        c.text(widen(d.displayName()), {names.x, row.y + 13, names.w, 22}, {15, Weight::Medium});
        c.text(formatId(d.id) + L"  ·  " + formatWhen(d.lastConnected), {names.x, row.y + 37, names.w, 18},
               {12, Weight::Light, kTextDim});
        if (twoColumns && !d.publicKey.empty()) {
            auto raw = base64Decode(d.publicKey);
            c.text(tr(L"Impronta chiave", L"Key fingerprint"), {parts.x, row.y + 13, parts.w, 20},
                   {11.5f, Weight::Light, kTextDim});
            if (raw)
                c.text(widen(crypto::keyFingerprint(*raw)), {parts.x, row.y + 37, parts.w, 18},
                       {12, Weight::Regular, kTextSoft});
        }
    }
    y = card.bottom() + kGap;

    const float trustedH = 108 + std::max<size_t>(1, trusted.size()) * 70.0f;
    Rect second{area.x, y, width, trustedH};
    ui.card(second);
    inner = second.inset(20, 18);
    heading(c, inner.takeTop(32, 4), tr(L"Autorizzati", L"Authorised"),
            tr(L"all'accesso senza conferma", L"for access without approval"));
    c.text(unattended
               ? tr(L"Questi computer entrano senza che tu debba accettare. Revoca chi non serve più.",
                    L"These computers get in without your approval. Revoke the ones you no longer need.")
               : tr(L"L'accesso non presidiato è disattivato: queste autorizzazioni sono sospese.",
                    L"Unattended access is off: these authorisations are suspended."),
           inner.takeTop(22, 10), {12.5f, Weight::Light, kTextDim});
    if (trusted.empty())
        c.text(tr(L"Nessuna autorizzazione. Puoi concederla accettando una richiesta.",
                  L"None. You can grant one while accepting a request."),
               inner.takeTop(50), {13.5f, Weight::Light, kTextDim});
    for (const TrustedEntry& t : trusted) {
        Rect row = inner.takeTop(64, 6);
        c.fill(row, Color(kWhite, 0.03f), 32);
        Rect parts = row.inset(14, 0);
        avatar(c, parts.takeLeft(38, 12).cx(), row.cy(), t.name);
        const std::wstring revoke = tr(L"Revoca", L"Revoke");
        const float w = ui.buttonWidth(revoke, false, 36);
        const Rect slot = parts.takeRight(w, 10);
        if (ui.button("trust." + t.publicKey, {slot.x, row.cy() - 18, w, 36}, revoke, ButtonKind::Ghost)) {
            engine.config().revoke(t.publicKey);
            // a running session from this key loses its automatic reconnection too
            if (auto raw = base64Decode(t.publicKey)) {
                Engine* e = &engine;
                engine.executor().post([e, key = *raw] { e->revokeResume(key); });
            }
            invalidate();
        }
        std::wstring perms;
        auto add = [&](bool on, const wchar_t* name) {
            if (on) perms += (perms.empty() ? L"" : L", ") + std::wstring(name);
        };
        add(t.permissions.view, tr(L"schermo", L"screen"));
        add(t.permissions.control, tr(L"controllo", L"control"));
        add(t.permissions.audio, tr(L"audio", L"audio"));
        add(t.permissions.files, tr(L"file system", L"file system"));
        add(t.permissions.shared, tr(L"cartella condivisa", L"shared folder"));
        add(t.permissions.clipboard, tr(L"appunti", L"clipboard"));
        c.text(widen(t.name) + L"  ·  " + formatId(t.id), {parts.x, row.y + 10, parts.w, 22}, {14.5f, Weight::Medium});
        c.text(perms + L"  ·  " + tr(L"ultimo accesso ", L"last access ") + formatWhen(t.lastSeen),
               {parts.x, row.y + 34, parts.w, 18}, {12, Weight::Light, kTextDim});
    }
    ui.endScroll(second.bottom() + offset - area.y);
}

// ------------------------------------------------------------------ settings

void MainWindow::settings(Ui& ui, Rect area) {
    Canvas& c = ui.c;
    const std::wstring names[] = {tr(L"Generale", L"General"), tr(L"Sicurezza", L"Security"), tr(L"Rete", L"Network"),
                                  tr(L"Video e audio", L"Video and audio"), tr(L"Informazioni", L"About")};
    const char* icons[] = {icon::kSliders, icon::kShield, icon::kGlobe, icon::kFilm, icon::kInfo};
    Rect menu = area.takeLeft(area.w < 900 ? 190.0f : 226.0f, kGap);
    ui.card(menu);
    Rect items = menu.inset(12, 14);
    for (int i = 0; i < 5; ++i) {
        const Rect r = items.takeTop(44, 6);
        const bool selected = section_ == i;
        if (ui.clicked("settings.menu" + std::to_string(i), r) && !selected) {
            section_ = i;
            loadDrafts();
            invalidate();
        }
        if (selected)
            c.fill(r, Color(kWhite, 0.96f), 22);
        else if (ui.hovered(r))
            c.fill(r, kChip, 22);
        const Color color = selected ? Color(kInk) : kTextSoft;
        c.path(icons[i], {r.x + 16, r.cy() - 9, 18, 18}, color, 1.5f);
        c.text(names[i], {r.x + 44, r.y, r.w - 50, r.h}, {13.5f, Weight::Medium, color});
    }
    ui.card(area);
    const Rect view = area.inset(8, 10);
    const std::string scrollId = "settings.page" + std::to_string(section_);
    const float offset = ui.beginScroll(scrollId, view);
    Rect body{view.x + 18, view.y + 8 - offset, view.w - 40, 4000};
    const float top = body.y;
    float bottom = top;
    switch (section_) {
        case 0: bottom = general(ui, body); break;
        case 1: bottom = security(ui, body); break;
        case 2: bottom = networkPage(ui, body); break;
        case 3: bottom = videoPage(ui, body); break;
        default: bottom = about(ui, body); break;
    }
    ui.endScroll(bottom - top + 28);
}

float MainWindow::general(Ui& ui, Rect area) {
    Engine& engine = App::get().engine();
    Config& config = engine.config();
    const Settings s = config.settings();
    area.y += 0;
    section(ui, area, tr(L"Lingua", L"Language"));
    const std::vector<std::wstring> languages = {tr(L"Automatica", L"Automatic"), L"Italiano", L"English"};
    const int current = s.language == "it" ? 1 : s.language == "en" ? 2 : 0;
    Rect seg = area.takeTop(40, 8);
    seg.w = std::min(seg.w, 380.0f);
    const int next = ui.segmented("general.language", seg, languages, current);
    if (next != current) {
        config.update([&](Settings& v) { v.language = next == 1 ? "it" : next == 2 ? "en" : ""; });
        ui.defer([] { App::get().applyLanguage(); });
    }
    divider(ui, area);
    section(ui, area, tr(L"Nome di questo computer", L"Name of this computer"),
            tr(L"È il nome che vede chi si collega.", L"This is the name shown to the other side."));
    {
        Rect row = area.takeTop(42, 10);
        row.w = std::min(row.w, 460.0f);
        const std::wstring save = tr(L"Salva", L"Save");
        const Rect button = row.takeRight(ui.buttonWidth(save, false, 42), 10);
        TextOptions o;
        o.maxLength = 48;
        const bool enter = ui.textInput("general.name", row, deviceName_, o);
        const bool changed = !deviceName_.empty() && narrow(deviceName_) != s.deviceName;
        if (ui.button("general.name.save", button, save, ButtonKind::Light, nullptr, changed) || (enter && changed)) {
            config.update([&](Settings& v) { v.deviceName = narrow(deviceName_); });
            toast(tr(L"Nome salvato", L"Name saved"));
        }
    }
    divider(ui, area);
    section(ui, area, tr(L"File ricevuti", L"Received files"));
    ui.c.text(config.downloadDirectory().wstring(), area.takeTop(22, 8), {13, Weight::Regular, kTextSoft});
    {
        Rect row = area.takeTop(38, 8);
        const std::wstring change = tr(L"Cambia cartella", L"Change folder"), open = tr(L"Apri", L"Open");
        if (ui.button("general.folder", row.takeLeft(ui.buttonWidth(change, true, 38), 10), change, ButtonKind::Ghost,
                      icon::kFolder))
            ui.defer([this] {
                const auto picked = pickFiles(hwnd_, true, false);
                if (!picked.empty())
                    App::get().engine().config().update(
                        [&](Settings& v) { v.downloadDir = narrow(picked.front()); });
                invalidate();
            });
        if (ui.button("general.folder.open", row.takeLeft(ui.buttonWidth(open, false, 38), 10), open,
                      ButtonKind::Ghost))
            ui.defer([] {
                const fs::path p = App::get().engine().config().downloadDirectory();
                std::error_code ec;
                fs::create_directories(p, ec);
                App::openPath(p);
            });
    }
    divider(ui, area);
    section(ui, area, tr(L"Avvio", L"Startup"));
#ifdef _WIN32
    if (ui.toggleRow("general.autostart", area, tr(L"Avvia FeliDesk con Windows", L"Start FeliDesk with Windows"),
                     tr(L"Parte ridotto nell'area di notifica. Serve per l'accesso non presidiato dopo un riavvio "
                        L"(dopo l'accesso dell'utente a Windows).",
                        L"Starts minimised to the notification area. Needed for unattended access after a reboot "
                        L"(once the user has signed in to Windows)."),
                     s.startWithWindows))
        App::get().setAutostart(!s.startWithWindows);
    if (ui.toggleRow("general.tray", area,
                     tr(L"La chiusura riduce nell'area di notifica", L"Closing keeps FeliDesk in the tray"),
                     tr(L"Se disattivato, chiudere la finestra termina FeliDesk.",
                        L"When off, closing the window quits FeliDesk."),
                     s.minimizeToTray))
#else
    if (ui.toggleRow("general.autostart", area, tr(L"Avvia FeliDesk con il desktop", L"Start FeliDesk with the desktop"),
                     tr(L"Parte senza finestra, in background. Serve per l'accesso non presidiato dopo un riavvio "
                        L"(dopo l'accesso dell'utente al desktop).",
                        L"Starts without a window, in the background. Needed for unattended access after a reboot "
                        L"(once the user has signed in to the desktop)."),
                     s.startWithWindows))
        App::get().setAutostart(!s.startWithWindows);
    if (ui.toggleRow("general.tray", area,
                     tr(L"La chiusura lascia FeliDesk in background", L"Closing keeps FeliDesk running in the background"),
                     tr(L"Se disattivato, chiudere la finestra termina FeliDesk. Per riaprire la finestra avvia di nuovo FeliDesk.",
                        L"When off, closing the window quits FeliDesk. To reopen the window start FeliDesk again."),
                     s.minimizeToTray))
#endif
        config.update([](Settings& v) { v.minimizeToTray = !v.minimizeToTray; });
    return area.y;
}

void MainWindow::chooseSharedFolder(Ui& ui) {
    ui.defer([this] {
        const auto picked = pickFiles(hwnd_, true, false);
        if (picked.empty()) return;
        Config& config = App::get().engine().config();
        if (!files::shareableFolder(picked.front(), config.directory()))
            toast(tr(L"Non si possono condividere dischi interi o cartelle di sistema e dei programmi",
                     L"Whole drives and system or program folders cannot be shared"));
        else
            config.update([&](Settings& v) { v.sharedFolder = narrow(picked.front()); });
        invalidate();
    });
}

float MainWindow::security(Ui& ui, Rect area) {
    Engine& engine = App::get().engine();
    Config& config = engine.config();
    const Settings s = config.settings();
    section(ui, area, tr(L"Connessioni in entrata", L"Incoming connections"));
    if (ui.toggleRow("sec.incoming", area, tr(L"Consenti richieste di connessione", L"Allow connection requests"), L"",
                     s.allowIncoming))
        config.update([](Settings& v) { v.allowIncoming = !v.allowIncoming; });
    if (ui.toggleRow("sec.skip", area,
                     tr(L"Il codice temporaneo basta per entrare", L"The temporary code is enough to get in"),
                     tr(L"Se attivo, chi digita il codice corretto entra senza la tua conferma, con i permessi "
                        L"predefiniti.",
                        L"When on, whoever types the right code gets in without your approval, with the default "
                        L"permissions."),
                     s.codeSkipsApproval))
        config.update([](Settings& v) { v.codeSkipsApproval = !v.codeSkipsApproval; });
    if (ui.toggleRow("sec.renew", area,
                     tr(L"Nuovo codice dopo ogni sessione", L"New code after every session"), L"",
                     s.renewCodeAfterSession))
        config.update([](Settings& v) { v.renewCodeAfterSession = !v.renewCodeAfterSession; });
    if (ui.toggleRow("sec.lock", area,
#ifdef _WIN32
                     tr(L"Blocca Windows al termine di una sessione", L"Lock Windows when a session ends"), L"",
#else
                     tr(L"Blocca lo schermo al termine di una sessione", L"Lock the screen when a session ends"), L"",
#endif
                     s.lockAfterSession))
        config.update([](Settings& v) { v.lockAfterSession = !v.lockAfterSession; });

    divider(ui, area);
    section(ui, area, tr(L"Permessi proposti", L"Default permissions"),
            tr(L"Preselezionati nella richiesta di connessione; puoi cambiarli ogni volta.",
               L"Preselected in the connection request; you can change them every time."));
    {
        const Permissions p = permissionRows(ui, "sec.default", area, s.defaultPermissions);
        if (!(p == s.defaultPermissions)) {
            config.update([&](Settings& v) { v.defaultPermissions = p; });
        }
        area.takeTop(4);
        const fs::path folder = config.sharedFolder();
        note(ui, area, tr(L"Cartella condivisa: ", L"Shared folder: ") + folder.wstring());
        note(ui, area, tr(L"Ogni sessione ha dentro la sua sottocartella: chi si collega vede solo quella.",
                          L"Each session has its own folder inside: the other side sees only that one."));
        std::error_code missing;
        if (fs::exists(folder, missing) && !files::shareableFolder(folder, config.directory()))
            note(ui, area, tr(L"Questa cartella non è utilizzabile: scegline un'altra.",
                              L"This folder cannot be used: choose another."),
                 Color(0xFF9A9E));
        Rect row = area.takeTop(38, 8);
        const std::wstring choose = tr(L"Scegli cartella", L"Choose folder"), open = tr(L"Apri", L"Open"),
                           clear = tr(L"Predefinita", L"Default");
        if (ui.button("sec.share.choose", row.takeLeft(ui.buttonWidth(choose, true, 38), 10), choose,
                      ButtonKind::Ghost, icon::kFolder))
            chooseSharedFolder(ui);
        if (ui.button("sec.share.open", row.takeLeft(ui.buttonWidth(open, false, 38), 10), open, ButtonKind::Ghost))
            ui.defer([folder] {
                std::error_code ec;
                fs::create_directories(folder, ec);
                App::openPath(folder);
            });
        if (!s.sharedFolder.empty() &&
            ui.button("sec.share.clear", row.takeLeft(ui.buttonWidth(clear, false, 38), 10), clear,
                      ButtonKind::Ghost)) {
            config.update([](Settings& v) { v.sharedFolder.clear(); });
            invalidate();
        }
    }

    divider(ui, area);
    section(ui, area, tr(L"Accesso non presidiato", L"Unattended access"),
            tr(L"Permette di collegarsi a questo PC quando non ci sei, con una password o da un dispositivo che hai "
               L"autorizzato. Durante la sessione l'indicatore resta sempre visibile.",
               L"Lets someone connect while you are away, with a password or from a device you authorised. The "
               L"session indicator is always shown."));
    if (ui.toggleRow("sec.unattended", area,
                     tr(L"Attiva l'accesso non presidiato", L"Enable unattended access"), L"", s.unattendedEnabled))
        config.update([](Settings& v) { v.unattendedEnabled = !v.unattendedEnabled; });
    if (s.unattendedEnabled) {
        const bool has = !s.unattendedSecret.empty();
        note(ui, area,
             has ? tr(L"Una password è impostata. Scrivine una nuova per sostituirla.",
                      L"A password is set. Enter a new one to replace it.")
                 : tr(L"Nessuna password: entrano solo i dispositivi autorizzati.",
                      L"No password: only authorised devices get in."),
             has ? Color(kSuccess) : kTextDim);
        TextOptions o;
        o.password = true;
        o.maxLength = 128;
        o.placeholder = tr(L"Almeno 10 caratteri", L"At least 10 characters");
        field(ui, area, "sec.pw1", tr(L"Nuova password", L"New password"), password_, o);
        o.placeholder = L"";
        const bool enter = field(ui, area, "sec.pw2", tr(L"Ripeti la password", L"Repeat the password"), password2_, o);
        if (!passwordError_.empty()) note(ui, area, passwordError_, Color(0xFF9A9E));
        Rect row = area.takeTop(40, 8);
        const std::wstring set = tr(L"Imposta password", L"Set password");
        const std::wstring remove = tr(L"Rimuovi password", L"Remove password");
        if (ui.button("sec.pw.set", row.takeLeft(ui.buttonWidth(set, false, 40), 10), set, ButtonKind::Primary,
                      nullptr, !password_.empty()) ||
            (enter && !password_.empty())) {
            if (password_.size() < 10) {
                passwordError_ = tr(L"La password deve avere almeno 10 caratteri.",
                                    L"The password needs at least 10 characters.");
            } else if (password_ != password2_) {
                passwordError_ = tr(L"Le due password non coincidono.", L"The passwords do not match.");
            } else {
                engine.setUnattendedPassword(narrow(password_));
                password_.clear();
                password2_.clear();
                passwordError_.clear();
                toast(tr(L"Password impostata", L"Password set"));
            }
            invalidate();
        }
        if (has && ui.button("sec.pw.remove", row.takeLeft(ui.buttonWidth(remove, false, 40), 10), remove,
                             ButtonKind::Ghost)) {
            engine.setUnattendedPassword("");
            toast(tr(L"Password rimossa", L"Password removed"));
        }
        area.takeTop(6);
        note(ui, area, tr(L"Permessi per chi entra con la password:", L"Permissions for password access:"));
        const Permissions p = permissionRows(ui, "sec.unattended.p", area, s.unattendedPermissions);
        if (!(p == s.unattendedPermissions)) {
            config.update([&](Settings& v) { v.unattendedPermissions = p; });
        }
    }
    divider(ui, area);
    section(ui, area, tr(L"Identità di questo computer", L"Identity of this computer"),
            tr(L"Confrontate l'impronta a voce per essere certi di parlare con il computer giusto.",
               L"Compare the fingerprint over the phone to be sure you reach the right computer."));
    ui.c.text(widen(crypto::keyFingerprint(engine.identity()->publicKey())), area.takeTop(28, 8),
              {17, Weight::Medium, kText, Align::Start, Align::Center, false, 0.8f});
    note(ui, area, tr(L"Per chiudere subito qualsiasi sessione in entrata premi Ctrl+Alt+F12.",
                      L"Press Ctrl+Alt+F12 to end any incoming session immediately."));
    return area.y;
}

float MainWindow::networkPage(Ui& ui, Rect area) {
    Canvas& c = ui.c;
    Engine& engine = App::get().engine();
    const Settings s = engine.config().settings();
    const NetworkState net = engine.network();
    section(ui, area, tr(L"Server di rendezvous", L"Rendezvous server"),
            tr(L"Mette in contatto i due computer. Schermo, file e comandi viaggiano direttamente tra voi, cifrati.",
               L"It introduces the two computers. Screen, files and input travel directly between you, encrypted."));
    const std::vector<std::wstring> modes = {tr(L"Usa un server", L"Use a server"),
                                             tr(L"Ospita su questo PC", L"Host on this PC")};
    Rect seg = area.takeTop(40, 12);
    seg.w = std::min(seg.w, 380.0f);
    const int mode = ui.segmented("net.mode", seg, modes, draftHost_ ? 1 : 0);
    if (mode != (draftHost_ ? 1 : 0)) {
        draftHost_ = mode == 1;
        invalidate();
    }
    std::wstring state;
    Color stateColor = kTextSoft;
    switch (net.status) {
        case net::ServerStatus::Online:
            state = tr(L"Collegato al server", L"Connected to the server");
            stateColor = Color(kSuccess);
            break;
        case net::ServerStatus::Connecting: state = tr(L"Collegamento in corso…", L"Connecting…"); break;
        case net::ServerStatus::Offline:
            state = serverErrorText(net.error);
            stateColor = Color(0xFF9A9E);
            break;
        default: state = tr(L"Non configurato", L"Not configured"); break;
    }
    if (!net.hostingError.empty()) {
        state = tr(L"Impossibile avviare il server: la porta è occupata?",
                   L"The server could not start: is the port already in use?");
        stateColor = Color(0xFF9A9E);
    } else if (net.hosting) {
        if (net.status == net::ServerStatus::Online)
            state = tr(L"Server attivo su questo PC", L"Server running on this PC");
        if (s.serverRelay && !net.relayRunning)
            state += tr(L" (relay non avviato: porta UDP occupata)", L" (relay not started: UDP port busy)");
    }
    note(ui, area, state, stateColor);

    if (!draftHost_) {
        TextOptions o;
        o.placeholder = L"felidesk://…";
        o.maxLength = 300;
        const bool enter = field(ui, area, "net.invite", tr(L"Invito ricevuto", L"Invite you received"), inviteInput_, o);
        const std::wstring use = tr(L"Usa invito", L"Use invite");
        Rect row = area.takeTop(38, 12);
        if (ui.button("net.invite.use", row.takeLeft(ui.buttonWidth(use, false, 38)), use, ButtonKind::Light, nullptr,
                      !inviteInput_.empty()) ||
            (enter && !inviteInput_.empty()))
            ui.defer([this] { useInvite(inviteInput_); });
        note(ui, area, tr(L"In alternativa inserisci indirizzo e chiave a mano:",
                          L"Or enter address and key by hand:"));
        o.placeholder = tr(L"es. 203.0.113.7:21116", L"e.g. 203.0.113.7:21116");
        field(ui, area, "net.url", tr(L"Indirizzo del server", L"Server address"), serverInput_, o);
        o.placeholder = L"";
        o.password = true;
        field(ui, area, "net.key", tr(L"Chiave di accesso", L"Access key"), keyInput_, o);
    } else {
        TextOptions o;
        o.digitsOnly = true;
        o.maxLength = 5;
        field(ui, area, "net.port", tr(L"Porta (TCP, e UDP per il relay)", L"Port (TCP, and UDP for the relay)"),
              portInput_, o, 160);
        if (ui.toggleRow("net.relay", area, tr(L"Relay STUN/TURN integrato", L"Built-in STUN/TURN relay"),
                         tr(L"Inoltra il traffico quando il collegamento diretto è impossibile.",
                            L"Forwards traffic when a direct link is impossible."),
                         draftRelay_))
            draftRelay_ = !draftRelay_, invalidate();
        o = {};
        o.placeholder = tr(L"vuoto = solo rete locale / IPv6", L"empty = local network / IPv6 only");
        o.maxLength = 100;
        label(c, area.takeTop(20, 4), tr(L"Indirizzo pubblico (IP o nome host)", L"Public address (IP or host name)"));
        Rect row = area.takeTop(42, 10);
        row.w = std::min(row.w, 460.0f);
        const std::wstring detect = detecting_ ? tr(L"Rilevo…", L"Detecting…") : tr(L"Rileva", L"Detect");
        const Rect button = row.takeRight(ui.buttonWidth(detect, false, 42), 10);
        ui.textInput("net.public", row, publicInput_, o);
        if (ui.button("net.detect", button, detect, ButtonKind::Ghost, nullptr, !detecting_)) {
            detecting_ = true;
            const std::string stun = narrow(stunInput_.empty() ? L"stun:stun.l.google.com:19302" : stunInput_);
            std::thread([this, stun] {
                const std::string address = net::detectPublicAddress(stun, 6000);
                App::get().post([this, address] {
                    detecting_ = false;
                    if (address.empty())
                        toast(tr(L"Indirizzo non rilevato", L"Address not detected"));
                    else
                        publicInput_ = widen(address);
                    invalidate();
                });
            }).detach();
            invalidate();
        }
        note(ui, area,
             tr(L"Da Internet servono sul router l'inoltro della porta TCP/UDP indicata e delle porte UDP "
                L"49160-49200 (relay). Con CGNAT l'inoltro non è possibile: usate IPv6 o un server esterno.",
                L"From the Internet, forward the TCP/UDP port above and UDP 49160-49200 (relay) on your router. "
                L"Behind CGNAT forwarding is impossible: use IPv6 or an external server."));
    }

    divider(ui, area);
    section(ui, area, tr(L"Attraversamento NAT", L"NAT traversal"));
    TextOptions o;
    o.maxLength = 200;
    o.placeholder = L"stun:stun.l.google.com:19302";
    field(ui, area, "net.stun", tr(L"Server STUN pubblico (vuoto per non usarlo)", L"Public STUN server (empty = none)"),
          stunInput_, o);
    o.placeholder = tr(L"facoltativo, es. turn.example.org:3478", L"optional, e.g. turn.example.org:3478");
    field(ui, area, "net.turn", tr(L"Relay TURN esterno", L"External TURN relay"), turnInput_, o);
    if (!turnInput_.empty()) {
        o.placeholder = L"";
        field(ui, area, "net.turnuser", tr(L"Utente TURN", L"TURN user"), turnUser_, o);
        o.password = true;
        field(ui, area, "net.turnpass", tr(L"Password TURN", L"TURN password"), turnPassword_, o);
    }
    area.takeTop(6);
    {
        Rect row = area.takeTop(44, 10);
        const std::wstring apply = tr(L"Applica", L"Apply");
        if (ui.button("net.apply", row.takeLeft(ui.buttonWidth(apply, true, 44) + 20, 12), apply, ButtonKind::Primary,
                      icon::kCheck)) {
            const int port = portInput_.empty() ? 0 : _wtoi(portInput_.c_str());
            const std::string url = net::normalizeServerUrl(narrow(serverInput_));
            if (draftHost_ && (port < 1024 || port > 65535)) {
                networkMessage_ = tr(L"La porta deve essere tra 1024 e 65535.", L"The port must be 1024-65535.");
            } else if (!draftHost_ && !serverInput_.empty() && url.empty()) {
                networkMessage_ = tr(L"Indirizzo del server non valido.", L"Invalid server address.");
            } else {
                const bool wasHost = s.hostServer;
                engine.config().update([&](Settings& v) {
                    v.hostServer = draftHost_;
                    if (draftHost_) {
                        v.serverPort = port;
                        v.serverRelay = draftRelay_;
                        v.serverPublicAddress = narrow(publicInput_);
                        // a friend's key must not become the key of our own server
                        if (!wasHost && !v.serverUrl.empty()) v.serverKey.clear();
                    } else {
                        v.serverUrl = url;
                        v.serverKey = narrow(keyInput_);
                    }
                    v.stunServer = narrow(stunInput_);
                    v.turnUrl = narrow(turnInput_);
                    v.turnUser = narrow(turnUser_);
                    v.turnPassword = narrow(turnPassword_);
                });
                engine.applySettings();
                networkMessage_.clear();
                invitesAt_ = 0;
                toast(tr(L"Impostazioni di rete applicate", L"Network settings applied"));
                ui.defer([this] { loadDrafts(); });
            }
            invalidate();
        }
        if (!networkMessage_.empty()) c.text(networkMessage_, row, {13, Weight::Regular, Color(0xFF9A9E)});
    }

    if (s.hostServer && net.hosting) {
        divider(ui, area);
        section(ui, area, tr(L"Inviti", L"Invites"),
                tr(L"Invia al tuo amico quello adatto: indirizzo pubblico da Internet, indirizzo 192.168/10.x nella "
                   L"stessa rete. L'invito contiene la chiave del server: non pubblicarlo.",
                   L"Send your friend the right one: the public address over the Internet, a 192.168/10.x address on "
                   L"the same network. The invite contains the server key: do not publish it."));
        if (steadyMs() - invitesAt_ > 5000) {
            invites_ = engine.inviteLinks();
            invitesAt_ = steadyMs();
        }
        int index = 0;
        for (const auto& link : invites_) {
            Rect row = area.takeTop(40, 6);
            row.w = std::min(row.w, 620.0f);
            c.fill(row, Color(kBlack, 0.2f), 20);
            const Rect button = row.takeRight(40, 6);
            // show the address, hide the key
            const std::string shown = link.substr(0, link.find("/#"));
            c.text(widen(shown) + L"/#••••••", row.inset(16, 0), {13, Weight::Regular, kTextSoft});
            if (ui.iconButton("net.copy" + std::to_string(index++), button.inset(2), icon::kCopy,
                              tr(L"Copia invito", L"Copy invite"), ButtonKind::Subtle)) {
                App::copyText(widen(link));
                toast(tr(L"Invito copiato", L"Invite copied"));
            }
        }
        const std::wstring renew = tr(L"Cambia chiave del server", L"Change the server key");
        Rect row = area.takeTop(38, 6);
        if (ui.button("net.newkey", row.takeLeft(ui.buttonWidth(renew, true, 38)), renew, ButtonKind::Ghost,
                      icon::kRefresh)) {
            engine.config().update([](Settings& v) { v.serverKey.clear(); });
            engine.applySettings();
            invitesAt_ = 0;
            toast(tr(L"Nuova chiave: i vecchi inviti non valgono più", L"New key: old invites stopped working"));
        }
    }
    return area.y;
}

float MainWindow::videoPage(Ui& ui, Rect area) {
    Config& config = App::get().engine().config();
    const Settings s = config.settings();
    if (!encodersKnown_) {
        encodersKnown_ = true;
#ifdef _WIN32
        try {
            const auto& device = GfxCore::get().device();
            encoders_ = video::listHardwareEncoders(device, Codec::H264);
            for (auto& n : video::listHardwareEncoders(device, Codec::Hevc)) encoders_.push_back(n);
            hevcDecoder_ = video::VideoDecoder::supports(Codec::Hevc);
        } catch (const std::exception&) {
        }
#else
        // on Linux the video is encoded and decoded in software, in H.264 only
        hevcDecoder_ = false;
#endif
    }
    section(ui, area, tr(L"Quando ti colleghi a un altro PC", L"When you connect to another PC"),
            tr(L"Valori iniziali delle nuove sessioni; puoi cambiarli anche dalla barra della sessione.",
               L"Starting values for new sessions; the session toolbar can change them too."));
    auto row = [&](const std::wstring& title, const std::string& id, const std::vector<std::wstring>& labels,
                   int current) {
        label(ui.c, area.takeTop(20, 4), title);
        Rect r = area.takeTop(40, 12);
        r.w = std::min(r.w, 520.0f);
        return ui.segmented(id, r, labels, current);
    };
    const int quality = row(tr(L"Qualità", L"Quality"), "video.quality",
                            {tr(L"Automatica", L"Automatic"), tr(L"Fluida", L"Smooth"), tr(L"Nitida", L"Sharp"),
                             tr(L"Risparmio", L"Data saver")},
                            static_cast<int>(s.quality));
    if (quality != static_cast<int>(s.quality))
        config.update([&](Settings& v) { v.quality = static_cast<Quality>(quality); });
    const int heights[] = {0, 2160, 1440, 1080, 720};
    int current = 0;
    for (int i = 0; i < 5; ++i)
        if (heights[i] == s.maxHeight) current = i;
    const int h = row(tr(L"Risoluzione massima", L"Maximum resolution"), "video.height",
                      {tr(L"Nativa", L"Native"), L"4K", L"1440p", L"1080p", L"720p"}, current);
    if (h != current) config.update([&](Settings& v) { v.maxHeight = heights[h]; });
    const int rates[] = {30, 60, 120, 144};
    int rate = 0;
    while (rate < 3 && rates[rate] < s.fps) ++rate;
    const int fps = row(tr(L"Fotogrammi al secondo", L"Frames per second"), "video.fps",
                        {L"30", L"60", L"120", L"144"}, rate);
    if (fps != rate) config.update([&](Settings& v) { v.fps = rates[fps]; });
    if (ui.toggleRow("video.hevc", area, tr(L"Preferisci H.265 (HEVC)", L"Prefer H.265 (HEVC)"),
                     hevcDecoder_ ? tr(L"Usato solo se anche il computer remoto ha un codificatore HEVC.",
                                       L"Used only if the remote computer has a HEVC encoder too.")
#ifdef _WIN32
                                  : tr(L"Questo PC non ha il decodificatore HEVC di Windows: si usa H.264.",
                                       L"This PC lacks the Windows HEVC decoder: H.264 is used."),
#else
                                  : tr(L"Su Linux il video si decodifica solo in H.264.",
                                       L"On Linux the video is decoded in H.264 only."),
#endif
                     s.preferHevc && hevcDecoder_, hevcDecoder_))
        config.update([](Settings& v) { v.preferHevc = !v.preferHevc; });
    divider(ui, area);
    if (ui.toggleRow("video.audio", area, tr(L"Riproduci l'audio remoto", L"Play remote audio"), L"", s.playAudio))
        config.update([](Settings& v) { v.playAudio = !v.playAudio; });
    if (ui.toggleRow("video.clip", area, tr(L"Sincronizza gli appunti", L"Synchronise the clipboard"),
                     tr(L"Testo e immagini, in entrambe le direzioni, se il computer remoto lo consente.",
                        L"Text and images, both ways, when the remote computer allows it."),
                     s.syncClipboard))
        config.update([](Settings& v) { v.syncClipboard = !v.syncClipboard; });
    divider(ui, area);
    section(ui, area, tr(L"Codificatori hardware di questo PC", L"Hardware encoders in this PC"));
    if (encoders_.empty())
        note(ui, area, tr(L"Nessuno rilevato: quando ricevi una connessione si usa la codifica software H.264.",
                          L"None found: incoming sessions use software H.264 encoding."));
    for (const auto& n : encoders_) note(ui, area, widen(n), kTextSoft);
    return area.y;
}

float MainWindow::about(Ui& ui, Rect area) {
    Canvas& c = ui.c;
    area.takeTop(8);
    Rect head = area.takeTop(64, 14);
    c.logo({head.x, head.y + 4, 56, 56});
    c.text(L"FeliDesk", {head.x + 72, head.y + 6, head.w - 72, 30}, {26, Weight::SemiBold});
    c.text(std::wstring(tr(L"Versione ", L"Version ")) + FD_VERSION_WSTRING, {head.x + 72, head.y + 38, head.w - 72, 20},
           {13, Weight::Light, kTextSoft});
    note(ui, area,
         tr(L"Controllo remoto personale, gratuito, senza account, pubblicità o limiti. Connessioni cifrate end-to-end.",
            L"Free personal remote control with no accounts, ads or limits. End-to-end encrypted connections."),
         kTextSoft);
    divider(ui, area);
    updates(ui, area);
    divider(ui, area);
    section(ui, area, tr(L"Scorciatoie", L"Shortcuts"));
    note(ui, area, tr(L"Ctrl+Alt+F12  —  interrompe le sessioni in entrata", L"Ctrl+Alt+F12  —  stops incoming sessions"),
         kTextSoft);
    note(ui, area, tr(L"Ctrl+Alt+Invio  —  schermo intero nella finestra di sessione",
                      L"Ctrl+Alt+Enter  —  full screen in the session window"),
         kTextSoft);
    divider(ui, area);
    Rect row = area.takeTop(40, 8);
    const std::wstring guide = tr(L"Guida", L"Guide"), licenses = tr(L"Licenze", L"Licences"),
                       logs = tr(L"Cartella dati e registro", L"Data and log folder");
    if (ui.button("about.guide", row.takeLeft(ui.buttonWidth(guide, true, 40), 10), guide, ButtonKind::Ghost,
                  icon::kFile))
        ui.defer([this] {
            const fs::path p = exePath().parent_path() / L"docs" / L"GUIDA.md";
            std::error_code ec;
            if (fs::exists(p, ec))
#ifdef _WIN32
                ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + p.native() + L"\"").c_str(), nullptr,
                              SW_SHOWNORMAL);
#else
                App::openPath(p);
#endif
            else
                toast(tr(L"Guida non trovata accanto al programma", L"Guide not found next to the program"));
        });
    const std::wstring news = tr(L"Novità", L"What's new");
    if (ui.button("about.news", row.takeLeft(ui.buttonWidth(news, true, 40), 10), news, ButtonKind::Ghost,
                  icon::kFile))
        ui.defer([this] { showNews(notesSince("", FD_VERSION_STRING)); });
    if (ui.button("about.licences", row.takeLeft(ui.buttonWidth(licenses, true, 40), 10), licenses, ButtonKind::Ghost,
                  icon::kFile))
        ui.defer([this] {
            const fs::path p = exePath().parent_path() / L"licenses";
            std::error_code ec;
            if (fs::exists(p, ec))
                App::openPath(p);
            else
                toast(tr(L"Cartella delle licenze non trovata", L"Licence folder not found"));
        });
    if (ui.button("about.logs", row.takeLeft(ui.buttonWidth(logs, true, 40), 10), logs, ButtonKind::Ghost,
                  icon::kFolder))
        ui.defer([] { App::openPath(App::get().options().dataDirectory); });
    return area.y;
}

}  // namespace fd::ui
