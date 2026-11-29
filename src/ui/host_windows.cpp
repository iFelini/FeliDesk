#include "ui/host_windows.h"

#include <windowsx.h>

#include <algorithm>
#include <optional>
#include <thread>

#include "input/remote_guard.h"
#include "ui/app.h"
#include "ui/session_window.h"  // the colours of the two pointers
#include "ui/snap.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

namespace {
constexpr float kBarWidth = 680, kBarHeight = 64, kExpandedHeight = 540;
constexpr float kPillWidth = 164, kPillHeight = 40;
// in DIPs: the distance kept from the edges, how near they draw the island, and how far it
// must be pushed beyond one to cross to another screen
constexpr float kEdgeMargin = 8, kEdgeSnap = 32, kCrossForce = 80;
constexpr UINT_PTR kMarkTimer = 21;
// where the owner left the island: kept for the next session (centre and top)
std::optional<POINT> gPlace;

RECT workArea(HMONITOR monitor) {
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(monitor, &mi);
    return mi.rcWork;
}
constexpr uint64_t kAcceptDelayMs = 900;
}  // namespace

RECT keepInside(RECT r, const RECT& area) {
    const LONG w = r.right - r.left, h = r.bottom - r.top;
    r.left = std::max(area.left, std::min(r.left, area.right - w));
    r.top = std::max(area.top, std::min(r.top, area.bottom - h));
    r.right = r.left + w;
    r.bottom = r.top + h;
    return r;
}

RequestWindow::RequestWindow(std::shared_ptr<HostSession> session) : session_(std::move(session)) {}

void RequestWindow::open() {
    const Settings settings = App::get().engine().config().settings();
    permissions_ = settings.defaultPermissions;
    if (auto trusted = App::get().engine().config().findTrusted(base64Encode(session_->peerKey())))
        permissions_ = trusted->permissions;
    WindowOptions o;
    o.title = tr(L"Richiesta di connessione — FeliDesk", L"Connection request — FeliDesk");
    o.width = 500;
    o.height = 620;
    o.minWidth = 500;
    o.minHeight = 560;
    o.customFrame = true;
    o.resizable = false;
    o.topmost = true;
    o.titleBar = 56;
    create(o);
    openedAt_ = steadyMs();
    show();
    FlashWindow(hwnd_, TRUE);
    MessageBeep(MB_ICONASTERISK);
}

void RequestWindow::draw(Ui& ui) {
    Canvas& c = ui.c;
    const HostSnapshot s = session_->snapshot();
    Rect all = clientRect();
    Rect bar = all.takeTop(52);
    c.logo({20, bar.cy() - 13, 26, 26});
    c.text(tr(L"Richiesta di connessione", L"Connection request"), {58, bar.y, bar.w - 120, bar.h},
           {15, Weight::Medium});
    windowButtons(ui, bar, false, false);

    Rect body = all.inset(24, 0);
    body.h -= 20;
    Rect actions = body.takeBottom(48, 10);
    Rect trustRow = body.takeBottom(40, 6);

    const float offset = ui.beginScroll("request", body);
    Rect area{body.x, body.y - offset, body.w, 2000};
    const float top = area.y;
    c.text(widen(s.peerName.empty() ? std::string("PC") : s.peerName), area.takeTop(34, 0), {24, Weight::SemiBold});
    c.text(formatId(s.peerId) + L"  ·  " +
               (s.knownDevice ? tr(L"dispositivo già autorizzato", L"previously authorised device")
                              : tr(L"vuole collegarsi a questo PC", L"wants to connect to this PC")),
           area.takeTop(24, 10), {13.5f, Weight::Light, kTextSoft});
    Rect verify = area.takeTop(92, 12);
    c.fill(verify, Color(kBlue, 0.10f), 22);
    c.stroke(verify, Color(kBlue, 0.65f), 22, 1.1f, true);
    Rect v = verify.inset(18, 10);
    c.text(s.codeVerified ? tr(L"✓ Ha inserito il codice corretto", L"✓ Entered the correct code")
                          : tr(L"Codice di verifica: confrontatelo a voce", L"Verification code: compare it aloud"),
           v.takeTop(20, 2), {12.5f, Weight::Regular, s.codeVerified ? Color(kSuccess) : kTextSoft});
    c.text(widen(s.sas), v.takeTop(36, 0),
           {28, Weight::SemiBold, kText, Align::Start, Align::Center, false, 1.5f});
    c.text(tr(L"Chiave ", L"Key ") + widen(s.fingerprint), v, {11, Weight::Light, kTextDim});

    c.text(tr(L"Cosa può fare", L"What they may do"), area.takeTop(26, 4), {15, Weight::Medium});
    auto row = [&](const char* id, const wchar_t* text, bool& value) {
        const Rect r = area.takeTop(34, 2);
        c.text(text, {r.x, r.y, r.w - 60, r.h}, {13.5f, Weight::Regular, kTextSoft});
        if (ui.toggle(id, r.right() - 8, r.cy(), value)) value = !value, invalidate();
    };
    row("req.view", tr(L"Vedere lo schermo", L"See the screen"), permissions_.view);
    row("req.control", tr(L"Controllare mouse e tastiera", L"Control mouse and keyboard"), permissions_.control);
    row("req.audio", tr(L"Ascoltare l'audio", L"Hear audio"), permissions_.audio);
    row("req.files", tr(L"Accesso al File System", L"File system access"), permissions_.files);
    row("req.shared", tr(L"Cartella condivisa (solo quella di questa sessione)",
                         L"Shared folder (only this session's own)"),
        permissions_.shared);
    row("req.clip", tr(L"Condividere gli appunti", L"Share the clipboard"), permissions_.clipboard);
    ui.endScroll(area.y - top);

    if (ui.checkbox("req.trust", trustRow,
                    tr(L"Autorizza questo dispositivo ad accedere anche senza la mia conferma",
                       L"Let this device connect in future without my approval"),
                    trust_))
        trust_ = !trust_, invalidate();

    // a short delay prevents accepting by an accidental click as the dialog appears
    const bool armed = steadyMs() - openedAt_ > kAcceptDelayMs;
    const uint64_t now = steadyMs();
    const uint64_t left = s.approvalDeadlineMs > now ? (s.approvalDeadlineMs - now + 999) / 1000 : 0;
    const float half = (actions.w - 12) / 2;
    if (ui.button("req.reject", actions.takeLeft(half, 12),
                  tr(L"Rifiuta", L"Decline") + std::wstring(L"  (") + std::to_wstring(left) + L")",
                  ButtonKind::Ghost))
        session_->reject();
    if (ui.button("req.accept", actions, tr(L"Accetta", L"Accept"), ButtonKind::Primary, icon::kCheck, armed))
        session_->approve(permissions_, trust_);
    // Enter and Space must never accept by default
    if (!armed) ui.animate();
}

void PointerMark::place(POINT desktop, const std::wstring& name, bool dimmed, bool arrow) {
    const uint64_t now = steadyMs();
    if (visible() && (desktop.x != at_.x || desktop.y != at_.y)) movedAt_ = now;
    const bool named = !movedAt_ || now - movedAt_ >= 500;
    const bool changed = name != name_ || dimmed != dimmed_ || arrow != arrow_ || named != named_;
    named_ = named;
    name_ = name;
    dimmed_ = dimmed;
    arrow_ = arrow;
    if (!hwnd()) {
        WindowOptions o;
        o.title = L"FeliDesk";
        o.width = o.minWidth = 260;
        o.height = o.minHeight = 52;
        o.customFrame = o.transparent = o.topmost = o.clickThrough = true;
        o.resizable = false;
        o.outOfCapture = outOfCapture_;
        if (!create(o)) return;
    }
    if (desktop.x != at_.x || desktop.y != at_.y || !visible()) {
        at_ = desktop;
        const float scale = GetDpiForWindow(hwnd_) / 96.0f;
        // the tip of the arrow, drawn at (6, 4), lies on the spot
        SetWindowPos(hwnd_, HWND_TOPMOST, desktop.x - static_cast<int>(6 * scale),
                     desktop.y - static_cast<int>(4 * scale), 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (!visible())
        show(false);
    else if (changed)
        invalidate();
}

void PointerMark::conceal() {
    movedAt_ = 0;
    if (hwnd() && visible()) hide();
}

void PointerMark::draw(Ui& ui) {
    Canvas& c = ui.c;
    const float opacity = dimmed_ ? kFadedPointer : 1.0f;
    if (arrow_) {
        const char* arrow = "M4 2 L4 19.5 L8.6 15.4 L11.6 22 L15 20.4 L12.1 14 L18.5 14 Z";
        const Rect r{2.8f, 2.4f, 19.2f, 19.2f};  // the size of the system one
        c.path(arrow, r, Color(colour_, opacity), 1, true);
        c.path(arrow, r, Color(kWhite, opacity), 1.4f);
    }
    if (!named_) return;
    const float w = std::min(clientRect().w - 24, c.textWidth(name_, 11.5f, Weight::SemiBold) + 18);
    const Rect tag{16, 22, w, 20};
    c.fill(tag, Color(colour_, opacity), 10);
    c.pushClip(tag);
    c.text(name_, {tag.x + 9, tag.y, 1000, tag.h}, {11.5f, Weight::SemiBold, Color(kInk, opacity)});
    c.popClip();
}

IndicatorWindow::IndicatorWindow(std::shared_ptr<HostSession> session)
    : session_(std::move(session)), viewerMark_(kMyPointer), ownerMark_(kOwnerPointer) {}

void IndicatorWindow::open() {
    WindowOptions o;
    o.title = tr(L"Sessione remota attiva — FeliDesk", L"Remote session active — FeliDesk");
    o.width = kBarWidth;
    o.height = kBarHeight;
    o.minWidth = kPillWidth;
    o.minHeight = kPillHeight;
    o.customFrame = true;
    o.transparent = true;
    o.resizable = false;
    o.topmost = true;
    o.toolWindow = true;
    o.titleBar = kBarHeight;
    create(o);
    RECT r{};
    GetWindowRect(hwnd_, &r);
    const int w = r.right - r.left;
    // where it was left, else at the top centre of the primary monitor
    POINT place{};
    if (!confined_) {
        place = {-4000, 40};
    } else if (gPlace && MonitorFromPoint(*gPlace, MONITOR_DEFAULTTONULL)) {
        place = *gPlace;
    } else {
        const RECT area = workArea(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
        place = {(area.left + area.right) / 2, area.top + 8};
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, place.x - w / 2, place.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    DragAcceptFiles(hwnd_, TRUE);
    SetTimer(hwnd_, kMarkTimer, 16, nullptr);
    show(false);
}

// On the controlled screen: the system pointer wears the colour of whoever uses it, with their
// name beside it once it rests, and the other one is shown faded where they left theirs.
void IndicatorWindow::updateMarks() {
    if (!confined_ || !session_->controlling()) {
        systemPointer().takeOff();
        viewerMark_.conceal();
        ownerMark_.conceal();
        return;
    }
    // the times first: read after the clock, a use just made would seem to lie ahead
    const uint64_t ownerUsed = input::ownerMouse().lastUse(), viewerUsed = session_->viewerUsedAt();
    const PointerUse use = pointerUse(steadyMs(), ownerUsed, viewerUsed);
    const bool worn = systemPointer().wear(use.viewer ? kMyPointer : kOwnerPointer, use.moving);
    const std::wstring viewerName = widen(session_->remoteName()), ownName = widen(session_->ownName());
    PointerMark& holder = use.viewer ? viewerMark_ : ownerMark_;
    PointerMark& other = use.viewer ? ownerMark_ : viewerMark_;
    CURSORINFO pointer{sizeof pointer};
    const bool shown = GetCursorInfo(&pointer) && (pointer.flags & CURSOR_SHOWING);
    if (shown && !use.moving)
        holder.place(pointer.ptScreenPos, use.viewer ? viewerName : ownName, true, !worn);
    else
        holder.conceal();
    const auto left = use.viewer ? input::ownerMouse().position() : session_->viewerPointer();
    if (left && (!shown || std::abs(left->x - pointer.ptScreenPos.x) > 12 ||
                 std::abs(left->y - pointer.ptScreenPos.y) > 12))
        other.place(*left, use.viewer ? ownName : viewerName, true);
    else
        other.conceal();
}

IndicatorWindow::~IndicatorWindow() { systemPointer().takeOff(); }

void IndicatorWindow::rememberPlace() const {
    RECT r{};
    GetWindowRect(hwnd_, &r);
    gPlace = POINT{(r.left + r.right) / 2, r.top};
}

// A new size without leaving the edge the island rests against.
void IndicatorWindow::resizeIsland() {
    const float scale = dpiScale();
    const int w = static_cast<int>((collapsed_ ? kPillWidth : kBarWidth) * scale);
    const int h = static_cast<int>(
        (collapsed_ ? kPillHeight : panel_ == Panel::None ? kBarHeight : kExpandedHeight) * scale);
    RECT now{};
    GetWindowRect(hwnd_, &now);
    const RECT area = workArea(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
    const int resting = static_cast<int>((kEdgeMargin + 2) * scale);
    int x = (now.left + now.right - w) / 2, y = now.top;
    if (now.left - area.left <= resting)
        x = now.left;
    else if (area.right - now.right <= resting)
        x = now.right - w;
    if (area.bottom - now.bottom <= resting) y = now.bottom - h;
    SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    rememberPlace();
    invalidate();
}

void IndicatorWindow::collapse(bool collapsed) {
    collapsed_ = collapsed;
    panel_ = Panel::None;
    ui_.clearFocus();
    resizeIsland();
}

void IndicatorWindow::refresh() {
    const int unread = session_->unreadChat();
    if (unread > seenUnread_ && panel_ != Panel::Chat) FlashWindow(hwnd_, TRUE);
    seenUnread_ = unread;
    if (!visible() || IsIconic(hwnd_)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    // keep the indicator above other windows
    if (!(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) || GetWindow(hwnd_, GW_HWNDPREV))
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    const HostSnapshot s = session_->snapshot();
    std::string now = std::to_string(s.activeSinceMs ? (steadyMs() - s.activeSinceMs) / 1000 : 0) + s.peerName +
                      s.permissions.toJson().dump() + (s.interrupted ? "!" : "") + std::to_string(unread) +
                      std::to_string(session_->chat().size());
    if (auto files = session_->transfers())
        for (const auto& t : files->transfers())
            now += std::to_string(t.id) + ':' + std::to_string(static_cast<int>(t.state)) + ':' + std::to_string(t.done);
    if (now != shown_) {
        shown_ = std::move(now);
        invalidate();
    }
}

void IndicatorWindow::select(Panel panel) {
    panel_ = panel_ == panel ? Panel::None : panel;
    resizeIsland();
    if (panel_ == Panel::Chat) ui_.focus("chat.input");
    invalidate();
}

LRESULT IndicatorWindow::handle(UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SYSCOMMAND && ((w & 0xFFF0) == SC_MINIMIZE || (w & 0xFFF0) == SC_CLOSE)) return 0;
    // Dragged by any part that is not a button, by the owner or by whoever is connected. The
    // system moves the window; it only needs to be told that this is its title bar.
    if (m == WM_NCHITTEST) return HTCLIENT;
    if (m == WM_LBUTTONDOWN) {
        const float x = GET_X_LPARAM(l) / dpiScale(), y = GET_Y_LPARAM(l) / dpiScale();
        if (y < (collapsed_ ? kPillHeight : kBarHeight) && !ui_.isInteractive(x, y)) {
            POINT p{};
            GetCursorPos(&p);
            ReleaseCapture();
            SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x, p.y));
            return 0;
        }
    }
    if (m == WM_TIMER && w == kMarkTimer) {
        updateMarks();
        return 0;
    }
    if (m == WM_ENTERSIZEMOVE) dragScreen_ = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    // never partly outside, drawn to the edges; another screen only when pushed through
    if (m == WM_MOVING) {
        POINT cursor{};
        GetCursorPos(&cursor);
        const float scale = dpiScale();
        MONITORINFO mi{sizeof mi};
        if (!dragScreen_ || !GetMonitorInfoW(dragScreen_, &mi) ||
            pushedThrough(cursor, mi.rcMonitor, static_cast<int>(kCrossForce * scale))) {
            if (HMONITOR other = MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL)) dragScreen_ = other;
            if (!dragScreen_) dragScreen_ = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        }
        auto r = reinterpret_cast<RECT*>(l);
        *r = snapInside(*r, workArea(dragScreen_), static_cast<int>(kEdgeSnap * scale),
                        static_cast<int>(kEdgeMargin * scale));
        return TRUE;
    }
    // and however else it is placed or resized, never partly outside
    if (m == WM_WINDOWPOSCHANGING && confined_) {
        auto position = reinterpret_cast<WINDOWPOS*>(l);
        if (!(position->flags & SWP_NOMOVE) || !(position->flags & SWP_NOSIZE)) {
            RECT now{};
            GetWindowRect(hwnd_, &now);
            const LONG x = position->flags & SWP_NOMOVE ? now.left : position->x;
            const LONG y = position->flags & SWP_NOMOVE ? now.top : position->y;
            const LONG cx = position->flags & SWP_NOSIZE ? now.right - now.left : position->cx;
            const LONG cy = position->flags & SWP_NOSIZE ? now.bottom - now.top : position->cy;
            const RECT wanted{x, y, x + cx, y + cy};
            const RECT kept = keepInside(wanted, workArea(MonitorFromRect(&wanted, MONITOR_DEFAULTTONEAREST)));
            if (kept.left != x || kept.top != y) {
                position->x = kept.left;
                position->y = kept.top;
                position->flags &= ~SWP_NOMOVE;
            }
        }
    }
    if (m == WM_EXITSIZEMOVE) rememberPlace();
    // a screen was removed or changed: back inside
    if (m == WM_DISPLAYCHANGE || m == WM_SETTINGCHANGE) {
        RECT r{};
        GetWindowRect(hwnd_, &r);
        SetWindowPos(hwnd_, nullptr, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        invalidate();
    }
    if (m == WM_DROPFILES) {
        const auto dropped = FilesPanel::droppedFiles(reinterpret_cast<HDROP>(w));
        auto manager = session_->transfers();
        const bool full = session_->snapshot().permissions.files;
        // dropping onto the chat sends attachments; a remote operator may only do that
        // with the permission on files, or it would hand itself any file of this computer
        if (panel_ == Panel::Chat) {
            if (full || !input::latestActionInjected()) ChatPanel::attach(session_, dropped);
            invalidate();
        } else if (manager && full && !dropped.empty()) {
            std::vector<fs::path> paths(dropped.begin(), dropped.end());
            std::thread([manager, paths] { manager->sendPaths(paths); }).detach();
            if (panel_ != Panel::Files) select(Panel::Files);
        }
        return 0;
    }
    return Window::handle(m, w, l);
}

// The six dots that say "hold here": shown while the pointer is over the island, all of which
// (buttons aside) can be dragged.
void IndicatorWindow::grip(Ui& ui, float x, float cy) {
    const Rect all = clientRect();
    if (!all.contains(ui.in.x, ui.in.y)) return;
    if (ui.in.y < (collapsed_ ? kPillHeight : kBarHeight) && !ui.isInteractive(ui.in.x, ui.in.y))
        ui.setCursor(LoadCursorW(nullptr, IDC_SIZEALL));
    for (int column = 0; column < 2; ++column)
        for (int row = -1; row <= 1; ++row)
            ui.c.circle(x + column * 5.0f, cy + row * 5.0f, 1.5f, kTextSoft);
}

// The island reduced: the live dot, the length of the session and the button that opens it,
// the two round ends at the same distance from every side.
void IndicatorWindow::pill(Ui& ui) {
    Canvas& c = ui.c;
    const HostSnapshot s = session_->snapshot();
    const Rect all = clientRect();
    constexpr float round = 28;
    const float edge = (all.h - round) / 2;
    c.fill(all, Color(kPanel, 0.94f), all.h / 2);
    c.stroke(all, kLineStrong, all.h / 2);
    const Color live(s.interrupted ? kWarning : kDanger);
    c.circle(edge + round / 2, all.cy(), round / 2, live.alpha(0.25f));
    c.circle(edge + round / 2, all.cy(), 5.5f, live);
    if (session_->unreadChat() > 0) c.circle(edge + round - 3, edge + 3, 4, Color(kBlue));
    c.text(formatDuration(s.activeSinceMs ? (steadyMs() - s.activeSinceMs) / 1000 : 0), all,
           {13, Weight::Medium, kText, Align::Center});
    if (ui.iconButton("ind.expand", {all.right() - edge - round, edge, round, round}, icon::kChevronDown, L"",
                      ButtonKind::Ghost))
        ui.defer([this] { collapse(false); });
    grip(ui, edge + round + 7, all.cy());  // after the button: it must know what is one
}

void IndicatorWindow::draw(Ui& ui) {
    if (collapsed_) return pill(ui);
    Canvas& c = ui.c;
    const HostSnapshot s = session_->snapshot();
    Rect all = clientRect();
    // round like the toolbar of whoever is connected
    const float radius = panel_ == Panel::None ? all.h / 2 : kBarHeight / 2;
    c.fill(all, Color(kPanel, 0.96f), radius);
    c.stroke(all, kLineStrong, radius);
    Rect bar = all.takeTop(kBarHeight);
    Rect in = bar.inset(12, 12);  // the same room on every side

    // "live" dot: someone can see this screen. It is deliberately not animated, because a
    // moving indicator would force a continuous video stream.
    const Color live(s.interrupted ? kWarning : kDanger);
    c.circle(in.x + 20, bar.cy(), 20, live.alpha(0.2f));
    c.circle(in.x + 20, bar.cy(), 6.5f, live);
    in.takeLeft(40);
    const float gripX = in.x + 9;
    in.takeLeft(26);

    const std::wstring stop = tr(L"Disconnetti", L"Disconnect");
    const float stopW = ui.buttonWidth(stop, false, 40);
    if (ui.button("ind.stop", in.takeRight(stopW, 10), stop, ButtonKind::Danger)) session_->disconnect();
    auto button = [&](const char* id, const char* iconPath, std::wstring_view tip, Panel panel, bool enabled,
                      int badge = 0) {
        const Rect slot = in.takeRight(40, 6);
        if (ui.iconButton(id, slot, iconPath, panel_ == Panel::None ? L"" : tip,
                          panel_ == panel ? ButtonKind::Light : ButtonKind::Ghost, enabled, badge))
            ui.defer([this, panel] { select(panel); });
    };
    if (ui.iconButton("ind.collapse", in.takeRight(40, 6), icon::kChevronUp,
                      panel_ == Panel::None ? L"" : tr(L"Riduci", L"Collapse"), ButtonKind::Ghost))
        ui.defer([this] { collapse(true); });
    button("ind.files", icon::kFolder, tr(L"File", L"Files"), Panel::Files,
           s.permissions.files || s.permissions.shared);
    button("ind.chat", icon::kChat, tr(L"Chat", L"Chat"), Panel::Chat, true,
           panel_ == Panel::Chat ? 0 : session_->unreadChat());
    button("ind.perms", icon::kShield, tr(L"Permessi", L"Permissions"), Panel::Permissions, true);

    const std::wstring who = widen(session_->remoteName());
    c.text(s.interrupted ? tr(L"Collegamento interrotto…", L"Connection interrupted…")
           : s.permissions.control
               ? who + tr(L" sta controllando questo PC", L" is controlling this PC")
               : who + tr(L" sta guardando questo PC", L" is viewing this PC"),
           {in.x, bar.y + 12, in.w, 20}, {13.5f, Weight::Medium});
    c.text(formatId(s.peerId) + L"  ·  " +
               formatDuration(s.activeSinceMs ? (steadyMs() - s.activeSinceMs) / 1000 : 0) + L"  ·  Ctrl+Alt+F12",
           {in.x, bar.y + 33, in.w, 18}, {11.5f, Weight::Light, kTextDim});

    grip(ui, gripX, bar.cy());
    if (panel_ == Panel::None) return;
    c.fill({16, kBarHeight - 1, all.w - 32, 1}, kLine);
    Rect body = all.inset(20, 12);
    if (panel_ == Panel::Permissions) {
        Permissions p = s.permissions;
        c.text(tr(L"Le modifiche valgono subito.", L"Changes apply immediately."), body.takeTop(24, 8),
               {12.5f, Weight::Light, kTextDim});
        auto row = [&](const char* id, const wchar_t* text, bool& value) {
            const Rect r = body.takeTop(48, 6);
            c.fill(r, Color(kWhite, 0.03f), 24);
            c.text(text, r.inset(18, 0), {14, Weight::Regular});
            if (ui.toggle(id, r.right() - 14, r.cy(), value)) value = !value;
        };
        row("ind.p.view", tr(L"Vedere lo schermo", L"See the screen"), p.view);
        row("ind.p.control", tr(L"Controllare mouse e tastiera", L"Control mouse and keyboard"), p.control);
        row("ind.p.audio", tr(L"Ascoltare l'audio", L"Hear audio"), p.audio);
        row("ind.p.files", tr(L"Accesso al File System", L"File system access"), p.files);
        row("ind.p.shared", tr(L"Cartella condivisa", L"Shared folder"), p.shared);
        row("ind.p.clip", tr(L"Condividere gli appunti", L"Share the clipboard"), p.clipboard);
        if (!(p == s.permissions)) session_->setPermissions(p);
        if (!s.video.encoder.empty()) {
            wchar_t info[200];
            swprintf_s(info, L"%d × %d · %.0f fps · %.1f Mbit/s · %ls", s.video.width, s.video.height,
                       s.video.sentFps, s.video.targetKbps / 1000.0, widen(s.video.encoder).c_str());
            c.text(info, body.takeBottom(22), {11.5f, Weight::Light, kTextDim, Align::Center});
        }
    } else if (panel_ == Panel::Chat) {
        chat_.draw(ui, body, session_, hwnd_);
    } else {
        files_.draw(ui, body, session_, s.permissions.files, s.permissions.files, s.permissions.shared, hwnd_);
    }
}

}  // namespace fd::ui
