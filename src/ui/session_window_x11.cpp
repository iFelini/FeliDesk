// The window of Linux for a session: the picture, the mouse and the keyboard. See ui/session_views.cpp for
// what is drawn over the picture.
#include "ui/session_window_x11.h"

#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <thread>

#include "core/log.h"
#include "input/keymap.h"
#include "input/remote_guard.h"
#include "ui/app.h"
#include "ui/session_window.h"
#include "ui/strings.h"

// Xlib last: its macros (None, Bool, Status ...) must not reach the headers above
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#undef None  // ours is Panel::None

namespace fd::ui {

using namespace theme;

constexpr uint64_t kMoveEveryMs = 8;  // between one movement sent and the next

SessionWindow::SessionWindow(std::shared_ptr<ViewerSession> session) : session_(std::move(session)) {}

SessionWindow::~SessionWindow() {
    detach();
    destroyPointerShape(cursor_);
}

void SessionWindow::open() {
    WindowOptions o;
    o.title = tr(L"FeliDesk — collegamento", L"FeliDesk — connection");
    o.width = 1180;
    o.height = 720;
    o.minWidth = 720;
    o.minHeight = 480;
    o.acceptDrops = true;
    create(o);
    physicalKeys_ = App::get().engine().config().settings().physicalKeys;
    // a picture arrives: draw it (called on the decoding thread)
    session_->receiver().setOutput([this] { invalidate(); });
    session_->setCursorListener([this] { invalidate(); });
}

void SessionWindow::detach() {
    if (detached_) return;
    detached_ = true;
    session_->setCursorListener(nullptr);
    session_->receiver().clearOutput();
}

void SessionWindow::onClose() {
    if (remoteInteraction()) {
        ui_.refuse();
        invalidate();
        return;
    }
    const auto session = session_;
    releaseRemoteInput();
    if (!detached_) session->disconnect();
    App::get().viewerClosed(session);  // destroys this window after the handler returns
}

void SessionWindow::refresh() {
    if (detached_) return;
    const ViewerSnapshot s = session_->snapshot();
    const int unread = session_->unreadChat();
    if (s.state == ViewerState::Active && seenState_ != ViewerState::Active)
        setTitle(L"FeliDesk — " + widen(s.peerName));
    if (unread > seenUnread_) requestAttention();
    seenState_ = s.state;
    seenUnread_ = unread;
    invalidate();
}

// The picture of the other screen, as large as fits beside the panel, with its proportions
void SessionWindow::paintVideo(Ui& ui, const ViewerSnapshot& s) {
    Canvas& c = ui.c;
    const bool live = s.state == ViewerState::Active || s.state == ViewerState::Reconnecting;
    if (!live || detached_) return background(c);
    Rect area = clientRect();
    if (panel_ != Panel::None) area.w -= kPanelWidth;
    c.clear(Color(0x0E0D12));
    bool have = false;
    session_->receiver().withFrame([&](const video::Image& img) {
        if (img.empty() || area.w < 16 || area.h < 16) return;
        remoteW_ = img.width;
        remoteH_ = img.height;
        const float scale = std::min(area.w / img.width, area.h / img.height);
        // on whole pixels of the screen: a picture shown as it is stays as sharp as it is
        const float k = dpiScale();
        auto whole = [k](float v) { return std::round(v * k) / k; };
        video_ = {whole(area.cx() - img.width * scale / 2), whole(area.cy() - img.height * scale / 2), whole(img.width * scale),
                  whole(img.height * scale)};
        c.frame(img.plane[0].data(), img.width, img.height, img.stride[0], video_);
        drawn_ = img.times;
        have = true;
    });
    if (!have) {
        c.text(tr(L"Aspetto la prima immagine…", L"Waiting for the first picture…"), area, {16, Weight::Light, kTextSoft, Align::Center});
        ui.animate();
    }
}

void SessionWindow::presented() {
    if (!detached_ && drawn_.decodedUs) session_->receiver().shown(drawn_);
    drawn_ = {};
}

void SessionWindow::setFullscreen(bool on) {
    fullscreen_ = on;
    Window::setFullscreen(on);
    invalidate();
}

void SessionWindow::screenshot() {
    video::Image image;
    session_->receiver().withFrame([&](const video::Image& img) { image = img; });
    bool saved = false;
    if (!image.empty()) {
        char name[80];
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        std::strftime(name, sizeof name, "FeliDesk %Y-%m-%d %H.%M.%S.png", &local);
        const fs::path folder = picturesFolder() / "FeliDesk";
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path file = uniquePath(folder / name);
        cairo_surface_t* s = cairo_image_surface_create_for_data(image.plane[0].data(), CAIRO_FORMAT_RGB24, image.width,
                                                                 image.height, image.stride[0]);
        saved = cairo_surface_write_to_png(s, pathUtf8(file).c_str()) == CAIRO_STATUS_SUCCESS;
        cairo_surface_destroy(s);
    }
    toast_ = saved ? tr(L"Schermata salvata in Immagini/FeliDesk", L"Screenshot saved to Pictures/FeliDesk")
                   : tr(L"Impossibile salvare la schermata", L"Could not save the screenshot");
    toastUntil_ = steadyMs() + 2800;
    invalidate();
}

// The combinations of the toolbar, as the scan codes of a PC keyboard
void SessionWindow::sendKeys(const std::vector<UINT>& keys) {
    auto event = [&](UINT vk, bool down) {
        uint16_t scan = 0;
        switch (vk) {
            case VK_LWIN: scan = 0x5B; break;
            case VK_LMENU: scan = 0x38; break;
            case VK_LCONTROL: scan = 0x1D; break;
            case VK_LSHIFT: scan = 0x2A; break;
            case VK_TAB: scan = 0x0F; break;
            case VK_ESCAPE: scan = 0x01; break;
            case VK_F4: scan = 0x3E; break;
            case 'D': scan = 0x20; break;
            case 'R': scan = 0x13; break;
            default: return;
        }
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::Key);
        e.scan = scan;
        e.vk = static_cast<uint16_t>(vk);
        e.flags = static_cast<uint8_t>((down ? kInputDown : 0) | (vk == VK_LWIN ? kInputExtended : 0));
        session_->sendInput(e);
    };
    for (UINT k : keys) event(k, true);
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) event(*it, false);
}

// While controlling, the pointer of this computer takes the shape of the remote one, in your colour
HCURSOR SessionWindow::remoteCursor(const video::CursorState& cursor, bool paused) {
    if (cursor.pixels.empty()) return LoadCursorW(nullptr, IDC_ARROW);
    if (cursor_ && cursor.shapeSerial == cursorSerial_ && paused == cursorPaused_) return cursor_;
    const Bytes tinted = tintPointer(cursor.pixels, kMyPointer, paused ? kFadedPointer : 1.0f);
    const HCURSOR made = createPointerShape(tinted.data(), cursor.width, cursor.height, cursor.hotX, cursor.hotY);
    if (!made) return LoadCursorW(nullptr, IDC_ARROW);
    destroyPointerShape(cursor_);
    cursor_ = made;
    cursorSerial_ = cursor.shapeSerial;
    cursorPaused_ = paused;
    return cursor_;
}

// Files dragged into the window: attachments with the chat open, else sent to the other computer.
// Sending files of this computer is up to the person at it, not to who may be controlling it.
bool SessionWindow::acceptsDrop() {
    if (detached_ || input::latestActionInjected()) return false;
    const ViewerSnapshot s = session_->snapshot();
    if (s.state != ViewerState::Active) return false;
    return panel_ == Panel::Chat || s.permissions.files || s.permissions.shared;
}

void SessionWindow::onDrop(const std::vector<std::wstring>& paths) {
    if (panel_ == Panel::Chat) {
        ChatPanel::attach(session_, paths);
    } else if (auto manager = session_->transfers()) {
        const std::vector<fs::path> files(paths.begin(), paths.end());
        const std::string folder = panel_ == Panel::Files ? files_.uploadTarget(*manager) : std::string();
        std::thread([manager, files, folder] { manager->sendPaths(files, false, folder); }).detach();
        if (panel_ != Panel::Files) togglePanel(Panel::Files);
    }
    invalidate();
}

bool SessionWindow::overChrome(float x, float y) const {
    for (const Rect& r : chrome_)
        if (r.contains(x, y)) return true;
    return false;
}

// A position of the window as the 0..65535 position over the remote monitor
bool SessionWindow::toNormalized(float x, float y, uint16_t& nx, uint16_t& ny) const {
    if (video_.w <= 1 || video_.h <= 1) return false;
    const float fx = std::clamp((x - video_.x) / (video_.w - 1), 0.0f, 1.0f);
    const float fy = std::clamp((y - video_.y) / (video_.h - 1), 0.0f, 1.0f);
    nx = static_cast<uint16_t>(fx * 65535.0f + 0.5f);
    ny = static_cast<uint16_t>(fy * 65535.0f + 0.5f);
    return true;
}

void SessionWindow::releaseRemoteInput() {
    buttonsDown_ = 0;
    keyboard_.reset();
    pendingMove_.reset();
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::ReleaseAll);
    session_->sendInput(e);
}

namespace {

// the X numbers of the buttons that are forwarded, and the ones the other computer knows them by
int16_t remoteButton(unsigned b) { return b == 1 ? 0 : b == 3 ? 1 : b == 2 ? 2 : b == 8 ? 3 : 4; }
// the bit of a button in the state of an X event; the side buttons have none
unsigned stateBit(unsigned b) { return b == 1 ? Button1Mask : b == 2 ? Button2Mask : b == 3 ? Button3Mask : 0; }

}  // namespace

void SessionWindow::releaseButton(unsigned b, float x, float y) {
    buttonsDown_ &= ~(1u << b);
    InputEvent m{};
    m.type = static_cast<uint8_t>(InputType::MouseButton);
    m.data = remoteButton(b);
    if (toNormalized(x, y, m.x, m.y)) m.flags = kInputHasPosition;
    pendingMove_.reset();  // the release says where the pointer is
    session_->sendInput(m);
}

void SessionWindow::syncControl() {
    const bool now = session_->canControl();
    if (now == controlling_) return;
    controlling_ = now;
    // whatever was held belongs to before: also after a reconnection, or control taken and given back
    if (now) releaseRemoteInput();
    buttonsDown_ = 0;
    keyboard_.reset();
    pendingMove_.reset();
}

void SessionWindow::checkButtons(unsigned state, float x, float y) {
    for (unsigned b = 1; b <= 3; ++b) {
        if (state & stateBit(b)) continue;
        uiButtons_ &= ~(1u << b);
        if (buttonsDown_ & (1u << b)) {
            FD_INFO("input: the release of button {} never came: sent now", b);
            releaseButton(b, x, y);
        }
    }
    // the same for the toolbar taken hold of: nothing holds it, and it stays where it is
    if (!(state & Button1Mask)) barHeld_ = false;
}

void SessionWindow::checkHeld() {
    unsigned buttons = 0;
    float x = 0, y = 0;
    char keys[32];
    if (!heldNow(buttons, x, y, keys)) return;
    checkButtons(buttons, x, y);
    std::vector<unsigned> gone;
    for (const auto& [code, release] : keyboard_.held())
        if (!(keys[(code / 8) % 32] & (1 << (code % 8)))) gone.push_back(code);
    for (const unsigned code : gone) {
        FD_INFO("input: the release of a key never came: sent now");
        send(keyboard_.release(code));
    }
}

void SessionWindow::send(const std::vector<InputEvent>& events) {
    for (const InputEvent& e : events) session_->sendInput(e);
}

bool SessionWindow::positional() {
    if (physicalKeys_) return true;
    const uint32_t theirs = session_->hostLayout();
    if (!theirs) return false;  // it cannot be told: characters arrive right whatever it is
    const uint64_t now = steadyMs();
    if (!layoutAt_ || now - layoutAt_ >= 500) {
        layoutAt_ = now;
        myLayout_ = input::serverLayoutId(xDisplay());
    }
    return theirs == myLayout_;
}

// By their place, the keys must come here as they are, dead keys too: the other computer composes them
bool SessionWindow::wantsRawKeys() {
    return !detached_ && !ui_.textFocused() && popup_ == Popup::None && session_->canControl() && positional();
}

input::LocalKey SessionWindow::localKey(void* raw) {
    input::LocalKey k = input::describeKey(&static_cast<XEvent*>(raw)->xkey);
    k.text = textOf(raw);
    return k;
}

void SessionWindow::sendPendingMove() {
    if (!pendingMove_) return;
    lastMove_ = steadyMs();
    session_->sendInput(*pendingMove_);
    pendingMove_.reset();
}

int SessionWindow::everyRound() {
    constexpr int kCheckEveryMs = 200;
    if (detached_) return -1;
    syncControl();
    if (!controlling_) return -1;
    int wait = -1;
    if (pendingMove_) {
        const uint64_t since = steadyMs() - lastMove_;
        if (since >= kMoveEveryMs)
            sendPendingMove();
        else
            wait = static_cast<int>(kMoveEveryMs - since);
    }
    if (buttonsDown_ || !keyboard_.held().empty()) {
        const uint64_t now = steadyMs();
        if (now - checkedAt_ >= kCheckEveryMs) {
            checkedAt_ = now;
            checkHeld();
        }
        wait = wait < 0 ? kCheckEveryMs : std::min(wait, kCheckEveryMs);
    }
    return wait;
}

// The mouse and the keyboard of this window go to the other computer, except where the interface of the
// window itself (toolbar, panels, a choice that is open, a text field) is.
bool SessionWindow::onRaw(void* raw) {
    XEvent& e = *static_cast<XEvent*>(raw);
    if (detached_) return false;
    const ViewerSnapshot s = session_->snapshot();
    syncControl();
    if (s.state != ViewerState::Active) return false;
    const float k = dpiScale();
    switch (e.type) {
        case MotionNotify: {
            const float x = e.xmotion.x / k, y = e.xmotion.y / k;
            checkButtons(e.xmotion.state, x, y);
            if (!session_->canControl() || barHeld_) return false;
            // while a button is held on the other computer, the movement is its, wherever it goes
            if (!buttonsDown_ && (overChrome(x, y) || popup_ != Popup::None || !video_.contains(x, y))) return false;
            InputEvent m{};
            m.type = static_cast<uint8_t>(InputType::MouseMove);
            if (!toNormalized(x, y, m.x, m.y)) return false;
            pendingMove_ = m;
            // about 120 moves a second is plenty; the one that comes too soon goes a moment later (everyRound),
            // so that the pointer over there always ends where this one stopped
            if (steadyMs() - lastMove_ >= kMoveEveryMs) sendPendingMove();
            return false;  // the interface also sees the movement
        }
        case ButtonPress:
        case ButtonRelease: {
            const float x = e.xbutton.x / k, y = e.xbutton.y / k;
            const bool press = e.type == ButtonPress;
            const unsigned b = e.xbutton.button;
            const unsigned bit = b < 32 ? 1u << b : 0;
            const bool wheel = b >= 4 && b <= 7;
            // a press tells what else is held (not this button yet)
            if (press && !wheel) {
                checkButtons(e.xbutton.state, x, y);
                if (!keyboard_.held().empty()) checkHeld();  // no click with a modifier left held over there
            }
            // a click that began on the interface ends there
            if (!press && (uiButtons_ & bit)) {
                uiButtons_ &= ~bit;
                return false;
            }
            if (press && popup_ != Popup::None && !overChrome(x, y)) {
                popup_ = Popup::None;  // a click outside an open choice closes it
                uiButtons_ |= bit;
                invalidate();
                return false;
            }
            const bool held = (buttonsDown_ & bit) != 0;
            if (press && (overChrome(x, y) || popup_ != Popup::None || barHeld_)) {
                uiButtons_ |= bit;
                return false;
            }
            if (!session_->canControl()) return false;
            if (!held && !video_.contains(x, y)) return false;
            InputEvent m{};
            m.flags = static_cast<uint8_t>(kInputHasPosition | (press ? kInputDown : 0));
            if (!toNormalized(x, y, m.x, m.y)) return false;
            if (b == 1 || b == 2 || b == 3 || b == 8 || b == 9) {
                if (!press && !held) return false;  // a release without a forwarded press belongs to this window
                m.type = static_cast<uint8_t>(InputType::MouseButton);
                m.data = remoteButton(b);
                if (press) {
                    ui_.clearFocus();
                    buttonsDown_ |= bit;
                    uiButtons_ &= ~bit;  // a button is held either here or over there
                } else {
                    buttonsDown_ &= ~bit;
                }
                pendingMove_.reset();  // the click says where the pointer is
            } else if (wheel) {
                if (!press) return true;
                m.type = static_cast<uint8_t>(InputType::Wheel);
                m.data = static_cast<int16_t>(b == 4 || b == 7 ? 120 : -120);
                m.flags = static_cast<uint8_t>(kInputHasPosition | (b >= 6 ? kInputHorizontal : 0));
                pendingMove_.reset();
            } else {
                return false;
            }
            session_->sendInput(m);
            return true;
        }
        case KeyPress:
        case KeyRelease: {
            const unsigned code = e.xkey.keycode;
            if (e.type == KeyPress && code && (e.xkey.state & ControlMask) && (e.xkey.state & Mod1Mask) &&
                XLookupKeysym(&e.xkey, 0) == XK_Return) {
                releaseRemoteInput();  // Ctrl and Alt are not left held over there
                setFullscreen(!fullscreen_);
                return true;
            }
            // what is held over there ends there, whatever has the keys here by now
            if (e.type == KeyRelease) {
                const std::vector<InputEvent> ups = keyboard_.release(code);
                if (ups.empty()) return false;
                sendPendingMove();
                send(ups);
                return true;
            }
            // typing in the chat or in a choice stays here
            if (ui_.textFocused() || popup_ != Popup::None || !session_->canControl()) return false;
            sendPendingMove();  // a key acts where the pointer is
            const bool places = positional();
            send(keyboard_.press(localKey(raw), places));
            return true;
        }
        case FocusOut:
            releaseRemoteInput();
            return false;
        default:
            return false;
    }
}

}  // namespace fd::ui
