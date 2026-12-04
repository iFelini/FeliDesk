// FeliDesk for Linux (X11). Without a command it opens the window of the program (as on Windows); with a
// command it works in the terminal, with a window only for the screen of the other computer:
//
//   felidesk                 the window of the program (--minimized: without showing it; --data DIR)
//   felidesk stop            ends the session on this computer (for a key of the desktop, on Wayland)
//   felidesk host            shares this screen; asks in the terminal before letting anybody in
//   felidesk view ID         shows the screen of another computer in a window and sends mouse and keys
//   felidesk config ...      server and name
//   felidesk server          runs a rendezvous and relay server (the one of FeliDeskServer) inside it
//
// The settings, identity and trusted devices are kept in ~/.config/FeliDesk (--data DIR for another place).
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "input/keyboard.h"
#include "net/signaling.h"
#include "session/engine.h"
#include "version.h"
#include "video/cpu_image.h"
#include "wayland/wayland_display.h"
#include "x11/x11_display.h"
#ifdef FD_WITH_GUI
#include <clocale>

#include "ui/app.h"
#endif

// Xlib last: its macros (None, Bool, Status ...) must not reach the headers above
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

using namespace fd;

namespace {

std::atomic<bool> gStop{false};
void onSignal(int) { gStop = true; }

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

void usage() {
    std::puts(
        "FeliDesk " FD_VERSION_STRING " per Linux (X11)\n\n"
        "Uso:\n"
        "  felidesk host   [opzioni]          condivide questo schermo; chiede conferma nel terminale\n"
        "  felidesk view ID [opzioni]         mostra lo schermo di un altro computer in una finestra\n"
        "  felidesk server [opzioni]          fa girare il server di collegamento dentro il programma\n"
        "  felidesk config [opzioni]          salva le impostazioni e mostra quelle attuali\n\n"
        "Opzioni:\n"
        "  --invite LINK        server dato da un invito (felidesk://indirizzo:porta/#chiave)\n"
        "  --server INDIRIZZO   server di collegamento (indirizzo:porta)\n"
        "  --key CHIAVE         chiave del server\n"
        "  --name NOME          nome di questo computer\n"
        "  --data CARTELLA      cartella dei dati (default ~/.config/FeliDesk): un'altra serve a provare su un solo computer\n"
        "  --code CODICE        (view) codice temporaneo mostrato dall'altro computer\n"
        "  --password PAROLA    (view) password per l'accesso non presidiato\n"
        "  --view-only          (view) guarda soltanto, senza mouse e tastiera\n"
        "  --port N             (server) porta del server (default 21116)\n"
        "  --help               questo testo");
}

struct Options {
    std::string command, id, invite, server, key, name, data, code, password;
    bool viewOnly = false;
    int port = 0;
};

bool parse(int argc, char** argv, Options& o) {
    if (argc < 2) return false;
    o.command = argv[1];
    int i = 2;
    if (o.command == "view") {
        if (argc < 3) return false;
        o.id = argv[i++];
    }
    for (; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "manca il valore di %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--invite") o.invite = value();
        else if (a == "--server") o.server = value();
        else if (a == "--key") o.key = value();
        else if (a == "--name") o.name = value();
        else if (a == "--data") o.data = value();
        else if (a == "--code") o.code = value();
        else if (a == "--password") o.password = value();
        else if (a == "--port") o.port = std::atoi(value().c_str());
        else if (a == "--view-only") o.viewOnly = true;
        else return false;
    }
    return true;
}

std::string spaced(const std::string& id) {
    // "123456789" -> "123 456 789"
    std::string out;
    for (size_t i = 0; i < id.size(); ++i) {
        if (i && i % 3 == 0) out += ' ';
        out += id[i];
    }
    return out;
}

const char* statusText(net::ServerStatus s) {
    switch (s) {
        case net::ServerStatus::NotConfigured: return "nessun server impostato";
        case net::ServerStatus::Connecting: return "collegamento al server...";
        case net::ServerStatus::Online: return "in linea";
        case net::ServerStatus::Offline: return "server non raggiungibile";
    }
    return "";
}

void applyOptions(Engine& engine, const Options& o) {
    std::string server = o.server, key = o.key;
    if (!o.invite.empty()) {
        if (const auto invite = net::parseInvite(o.invite)) {
            server = invite->url;
            key = invite->key;
        } else {
            std::fprintf(stderr, "l'invito non e' valido\n");
            std::exit(2);
        }
    }
    engine.config().update([&](Settings& s) {
        if (!server.empty()) s.serverUrl = server;
        if (!key.empty()) s.serverKey = key;
        if (!o.name.empty()) s.deviceName = o.name;
        if (o.command == "server") {
            s.hostServer = true;
            if (o.port) s.serverPort = o.port;
        }
    });
}

// ---- a bar across the top of the screen while somebody is connected: the indicator that cannot be missed
class IndicatorBar {
public:
    ~IndicatorBar() { hide(); }
    void show(const std::string& text) {
        if (!display_) display_ = XOpenDisplay(nullptr);
        if (!display_) return;
        if (!window_) {
            const int w = DisplayWidth(display_, 0);
            XSetWindowAttributes a{};
            a.override_redirect = True;
            a.background_pixel = 0xC0302A;
            a.event_mask = ExposureMask;
            window_ = XCreateWindow(display_, DefaultRootWindow(display_), 0, 0, static_cast<unsigned>(w), 22, 0, CopyFromParent,
                                    InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &a);
            // the bar is a courtesy of this program, not part of the picture sent: nothing else to set up
            XMapRaised(display_, window_);
        }
        text_ = text;
        draw();
    }
    void hide() {
        if (display_ && window_) {
            XDestroyWindow(display_, window_);
            window_ = 0;
            XFlush(display_);
        }
        if (display_ && !window_) {
            XCloseDisplay(display_);
            display_ = nullptr;
        }
    }
    void keepOnTop() {
        if (display_ && window_) {
            XRaiseWindow(display_, window_);
            XEvent e;
            while (XPending(display_)) {
                XNextEvent(display_, &e);
                if (e.type == Expose) draw();
            }
            XFlush(display_);
        }
    }

private:
    void draw() {
        GC gc = XCreateGC(display_, window_, 0, nullptr);
        XSetForeground(display_, gc, 0xFFFFFF);
        XDrawString(display_, window_, gc, 10, 15, text_.c_str(), static_cast<int>(text_.size()));
        XFreeGC(display_, gc);
        XFlush(display_);
    }
    ::Display* display_ = nullptr;
    Window window_ = 0;
    std::string text_;
};

int runHost(Engine& engine) {
    engine.start();
    std::printf("FeliDesk %s: questo computer e' pronto ad essere controllato.\n", FD_VERSION_STRING);
    std::printf("  ID:      %s\n  Codice:  %s\n", spaced(engine.myId()).c_str(), engine.temporaryCode().c_str());
    std::printf("  Nome:    %s\n", engine.config().settings().deviceName.c_str());
    std::printf("Chi si collega deve scrivere l'ID; qui compare la richiesta. Ctrl+C per uscire.\n\n");
    if (x11::underWayland() && !wayland::controlSupported())
        std::puts("ATTENZIONE: questa e' una sessione Wayland. Lo schermo non si puo' catturare ne' comandare:\n"
                  "per farti controllare accedi con una sessione X11 (Xorg).\n");
    auto lastStatus = net::ServerStatus::NotConfigured;
    std::string lastError;
    IndicatorBar bar;
    bool asked = false;
    HostState lastState = HostState::Ended;
    std::string activePeer;
    while (!gStop) {
        const auto net = engine.network();
        if (net.status != lastStatus || net.error != lastError) {
            lastStatus = net.status;
            lastError = net.error;
            std::printf("[rete] %s%s%s\n", statusText(net.status), net.error.empty() ? "" : " - ", net.error.c_str());
            if (net.status == net::ServerStatus::NotConfigured)
                std::printf("       imposta un server con: felidesk config --invite LINK  (oppure --server ... --key ...)\n");
        }
        auto host = engine.hostSession();
        if (!host) {
            if (lastState == HostState::Active) std::puts("[FINE] sessione terminata.");
            asked = false;
            lastState = HostState::Ended;
            bar.hide();
        } else {
            const HostSnapshot snap = host->snapshot();
            if (snap.state == HostState::AwaitingApproval && !asked) {
                asked = true;
                std::printf("\n=== Richiesta di collegamento ===\n  da:    %s (%s)\n  codice di controllo: %s  (deve essere uguale sull'altro computer)\n",
                            snap.peerName.c_str(), spaced(snap.peerId).c_str(), snap.sas.c_str());
                std::printf("  chiave: %s%s\n", snap.fingerprint.c_str(), snap.knownDevice ? "  (dispositivo gia' conosciuto)" : "");
                std::printf("Consenti [v]ista, [c]ontrollo completo, [n]o ? ");
                std::fflush(stdout);
                std::string answer;
                for (int waited = 0; waited < 60 * 5 && !gStop; ++waited) {
                    pollfd p{STDIN_FILENO, POLLIN, 0};
                    if (::poll(&p, 1, 200) > 0 && (p.revents & POLLIN)) {
                        std::getline(std::cin, answer);
                        break;
                    }
                    auto h2 = engine.hostSession();
                    if (!h2 || h2->snapshot().state != HostState::AwaitingApproval) {
                        answer = "?";  // decided elsewhere or gone
                        break;
                    }
                }
                host = engine.hostSession();
                if (host && host->snapshot().state == HostState::AwaitingApproval) {
                    if (!answer.empty() && (answer[0] == 'c' || answer[0] == 'C')) {
                        host->approve(Permissions{true, true, true, false, true, false}, false);
                        std::puts("  accettato: vista e controllo.");
                    } else if (!answer.empty() && (answer[0] == 'v' || answer[0] == 'V')) {
                        host->approve(Permissions{true, false, false, false, false, false}, false);
                        std::puts("  accettato: solo vista.");
                    } else {
                        host->reject();
                        std::puts("  rifiutato.");
                    }
                }
            }
            if (snap.state != lastState) {
                lastState = snap.state;
                if (snap.state == HostState::Active) {
                    activePeer = snap.peerName;
                    std::printf("\n[ATTIVO] %s sta guardando questo schermo%s. Scrivi 'q' e Invio per interrompere.\n", snap.peerName.c_str(),
                                snap.permissions.control ? " e lo controlla" : "");
                    bar.show("FeliDesk: schermo condiviso con " + snap.peerName + (snap.permissions.control ? " (controllo attivo)" : " (solo vista)"));
                } else if (snap.state == HostState::Ended) {
                    std::puts("[FINE] sessione terminata.");
                    bar.hide();
                }
            }
            if (snap.state == HostState::Active) {
                bar.keepOnTop();
                pollfd p{STDIN_FILENO, POLLIN, 0};
                if (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
                    std::string line;
                    std::getline(std::cin, line);
                    if (!line.empty() && (line[0] == 'q' || line[0] == 'Q')) {
                        std::puts("[FINE] sessione interrotta da te.");
                        engine.disconnectIncoming();
                    }
                }
            }
        }
        sleepMs(150);
    }
    bar.hide();
    engine.shutdown();
    std::puts("\nUscito.");
    return 0;
}

int runServer(Engine& engine) {
    engine.start();
    std::printf("FeliDesk %s: server di collegamento in funzione sulla porta %d.\n", FD_VERSION_STRING,
                engine.config().settings().serverPort);
    sleepMs(1000);
    const auto links = engine.inviteLinks();
    if (links.empty()) {
        // no address was found: the invite is the same with the address of this computer written in
        const auto& settings = engine.config().settings();
        std::printf("  invito: %s   (al posto di INDIRIZZO l'indirizzo di questo computer)\n",
                    net::makeInvite("INDIRIZZO:" + std::to_string(settings.serverPort), settings.serverKey).c_str());
    }
    for (const auto& l : links) std::printf("  invito: %s\n", l.c_str());
    std::printf("Apri sul router/firewall: TCP %d e UDP %d. Ctrl+C per uscire.\n", engine.config().settings().serverPort,
                engine.config().settings().serverPort);
    while (!gStop) sleepMs(300);
    engine.shutdown();
    return 0;
}

// ---- the window that shows the other screen
class ViewerWindow {
public:
    ViewerWindow(std::shared_ptr<ViewerSession> session, bool control) : session_(std::move(session)), control_(control) {}
    ~ViewerWindow() {
        if (inputContext_) XDestroyIC(inputContext_);
        if (inputMethod_) XCloseIM(inputMethod_);
        if (display_) {
            if (window_) XDestroyWindow(display_, window_);
            XCloseDisplay(display_);
        }
    }

    bool open(const std::string& title) {
        display_ = XOpenDisplay(nullptr);
        if (!display_) return false;
        const int sw = DisplayWidth(display_, 0), sh = DisplayHeight(display_, 0);
        XSetWindowAttributes a{};
        a.background_pixel = 0x101010;
        a.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                       PointerMotionMask | FocusChangeMask | EnterWindowMask | LeaveWindowMask;
        window_ = XCreateWindow(display_, DefaultRootWindow(display_), 0, 0, static_cast<unsigned>(sw * 3 / 4), static_cast<unsigned>(sh * 3 / 4), 0,
                                CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWEventMask, &a);
        XStoreName(display_, window_, title.c_str());
        wmDelete_ = XInternAtom(display_, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(display_, window_, &wmDelete_, 1);
        XMapWindow(display_, window_);
        // a held key repeats as presses, without releases in between: as on Windows
        Bool supported = False;
        XkbSetDetectableAutoRepeat(display_, True, &supported);
        std::setlocale(LC_CTYPE, "");
        XSetLocaleModifiers("");
        inputMethod_ = XOpenIM(display_, nullptr, nullptr, nullptr);
        if (inputMethod_)
            inputContext_ = XCreateIC(inputMethod_, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow,
                                      window_, XNFocusWindow, window_, nullptr);
        if (inputContext_) XSetICFocus(inputContext_);
        XFlush(display_);
        width_ = sw * 3 / 4;
        height_ = sh * 3 / 4;
        return true;
    }

    void frameReady() { dirty_ = true; }

    // returns false when the window was closed
    bool pump() {
        while (XPending(display_)) {
            XEvent e;
            XNextEvent(display_, &e);
            // keys that travel by their place come as they are: the other computer puts dead keys together
            const bool places = (e.type == KeyPress || e.type == KeyRelease) && positional();
            if (!places && XFilterEvent(&e, None)) continue;
            switch (e.type) {
                case ClientMessage:
                    if (static_cast<Atom>(e.xclient.data.l[0]) == wmDelete_) return false;
                    break;
                case ConfigureNotify:
                    width_ = e.xconfigure.width;
                    height_ = e.xconfigure.height;
                    dirty_ = true;
                    break;
                case Expose: dirty_ = true; break;
                case MappingNotify: XRefreshKeyboardMapping(&e.xmapping); break;  // the keyboard layout changed
                case MotionNotify:
                    if (control_) motion(e.xmotion.x, e.xmotion.y);
                    break;
                case ButtonPress:
                case ButtonRelease:
                    if (control_) button(e.xbutton);
                    break;
                case KeyPress:
                case KeyRelease:
                    if (control_) key(e.xkey);
                    break;
                case FocusOut:
                case LeaveNotify:
                    if (control_ && e.type == FocusOut) release();
                    break;
                default: break;
            }
        }
        if (dirty_.exchange(false)) paint();
        return true;
    }

private:
    // where the picture is drawn inside the window (the aspect ratio is kept)
    struct Fit {
        int x = 0, y = 0, w = 0, h = 0;
    };
    Fit fit() const {
        Fit f;
        if (frameW_ <= 0 || frameH_ <= 0) return f;
        const double scale = std::min(double(width_) / frameW_, double(height_) / frameH_);
        f.w = std::max(2, static_cast<int>(frameW_ * scale)) & ~1;
        f.h = std::max(2, static_cast<int>(frameH_ * scale)) & ~1;
        f.x = (width_ - f.w) / 2;
        f.y = (height_ - f.h) / 2;
        return f;
    }

    void paint() {
        video::Image view;
        bool have = false;
        session_->receiver().withFrame([&](const video::Image& img) {
            frameW_ = img.width;
            frameH_ = img.height;
            const Fit f = fit();
            if (f.w > 0) {
                video::scaleBgra(img, f.w, f.h, scaled_);
                have = true;
            }
        });
        if (!have) return;
        const Fit f = fit();
        XImage* image = XCreateImage(display_, DefaultVisual(display_, 0), static_cast<unsigned>(DefaultDepth(display_, 0)), ZPixmap, 0,
                                     reinterpret_cast<char*>(scaled_.plane[0].data()), static_cast<unsigned>(f.w), static_cast<unsigned>(f.h),
                                     32, scaled_.stride[0]);
        if (!image) return;
        GC gc = XCreateGC(display_, window_, 0, nullptr);
        if (f.x > 0 || f.y > 0) XClearWindow(display_, window_);
        XPutImage(display_, window_, gc, image, 0, 0, f.x, f.y, static_cast<unsigned>(f.w), static_cast<unsigned>(f.h));
        XFreeGC(display_, gc);
        image->data = nullptr;  // the picture belongs to scaled_
        XDestroyImage(image);
        XFlush(display_);
    }

    void normalised(int px, int py, InputEvent& e) {
        const Fit f = fit();
        if (f.w <= 1 || f.h <= 1) return;
        const double nx = std::clamp((px - f.x) / double(f.w - 1), 0.0, 1.0);
        const double ny = std::clamp((py - f.y) / double(f.h - 1), 0.0, 1.0);
        e.x = static_cast<uint16_t>(nx * 65535.0 + 0.5);
        e.y = static_cast<uint16_t>(ny * 65535.0 + 0.5);
    }

    void motion(int px, int py) {
        const uint64_t now = steadyMs();
        if (now - lastMove_ < 8) return;  // about 120 moves a second is plenty
        lastMove_ = now;
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::MouseMove);
        normalised(px, py, e);
        session_->sendInput(e);
    }

    void button(const XButtonEvent& b) {
        const bool down = b.type == ButtonPress;
        InputEvent e{};
        e.flags = static_cast<uint8_t>(kInputHasPosition | (down ? kInputDown : 0));
        normalised(b.x, b.y, e);
        switch (b.button) {
            case 1: case 3: case 2:
                e.type = static_cast<uint8_t>(InputType::MouseButton);
                e.data = b.button == 1 ? 0 : b.button == 3 ? 1 : 2;
                break;
            case 8: case 9:
                e.type = static_cast<uint8_t>(InputType::MouseButton);
                e.data = b.button == 8 ? 3 : 4;
                break;
            case 4: case 5: case 6: case 7:
                if (!down) return;  // a notch is a press and a release: once
                e.type = static_cast<uint8_t>(InputType::Wheel);
                e.data = static_cast<int16_t>(b.button == 4 || b.button == 7 ? 120 : -120);
                e.flags = static_cast<uint8_t>(kInputHasPosition | (b.button >= 6 ? kInputHorizontal : 0));
                break;
            default: return;
        }
        session_->sendInput(e);
    }

    // Whether the keys travel by their place: both computers have the same layout. Otherwise each keeps
    // its own and what is written here travels as characters (input/keyboard.h), as in the window of the program.
    bool positional() {
        const uint32_t theirs = session_->hostLayout();
        if (!theirs) return false;
        const uint64_t now = steadyMs();
        if (!layoutAt_ || now - layoutAt_ >= 500) {
            layoutAt_ = now;
            myLayout_ = input::serverLayoutId(display_);
        }
        return theirs == myLayout_;
    }

    void send(const std::vector<InputEvent>& events) {
        for (const InputEvent& e : events) session_->sendInput(e);
    }

    void key(XKeyEvent& k) {
        if (k.type == KeyRelease) return send(keyboard_.release(k.keycode));
        input::LocalKey local = input::describeKey(&k);
        local.text = input::writtenText(inputContext_, &k);
        send(keyboard_.press(local, positional()));
    }

    void release() {
        InputEvent e{};
        e.type = static_cast<uint8_t>(InputType::ReleaseAll);
        session_->sendInput(e);
        keyboard_.reset();
    }

    std::shared_ptr<ViewerSession> session_;
    bool control_;
    ::Display* display_ = nullptr;
    Window window_ = 0;
    Atom wmDelete_ = 0;
    int width_ = 0, height_ = 0, frameW_ = 0, frameH_ = 0;
    std::atomic<bool> dirty_{true};
    uint64_t lastMove_ = 0;
    video::Image scaled_;
    XIM inputMethod_ = nullptr;  // puts dead keys together with the next one
    XIC inputContext_ = nullptr;
    input::KeyboardSender keyboard_;
    uint32_t myLayout_ = 0;
    uint64_t layoutAt_ = 0;
};

const char* endText(const std::string& reason) {
    if (reason == "declined") return "l'altro computer ha rifiutato";
    if (reason == "badcode") return "codice sbagliato";
    if (reason == "badpassword") return "password sbagliata";
    if (reason == "offline") return "l'altro computer non e' in linea";
    if (reason == "closed") return "l'altro computer ha chiuso la sessione";
    if (reason == "timeout") return "nessuna risposta (la richiesta non e' stata accettata in tempo)";
    if (reason == "local") return "chiusa da te";
    return reason.c_str();
}

int runView(Engine& engine, const Options& o) {
    engine.start();
    std::printf("FeliDesk %s: collegamento a %s...\n", FD_VERSION_STRING, spaced(o.id).c_str());
    if (engine.config().settings().serverUrl.empty()) {
        std::fprintf(stderr, "nessun server impostato: felidesk config --invite LINK\n");
        return 2;
    }
    for (int i = 0; i < 100 && !gStop && engine.network().status != net::ServerStatus::Online; ++i) sleepMs(100);
    if (engine.network().status != net::ServerStatus::Online) {
        std::fprintf(stderr, "il server non e' raggiungibile (%s)\n", engine.network().error.c_str());
        return 1;
    }
    ConnectRequest request;
    std::string digits;
    for (char c : o.id)
        if (c >= '0' && c <= '9') digits += c;
    request.id = digits;
    request.viewOnly = o.viewOnly;
    if (!o.code.empty()) {
        request.method = AuthMethod::Code;
        request.secret = o.code;
    } else if (!o.password.empty()) {
        request.method = AuthMethod::Password;
        request.secret = o.password;
    }
    std::string error;
    auto session = engine.connect(request, error);
    if (!session) {
        std::fprintf(stderr, "non posso collegarmi: %s\n", error == "badid" ? "ID non valido" : error == "self" ? "e' questo stesso computer" : error.c_str());
        return 1;
    }
    std::unique_ptr<ViewerWindow> window;
    ViewerState last = ViewerState::Connecting;
    bool printed = false;
    while (!gStop) {
        const ViewerSnapshot snap = session->snapshot();
        if (snap.state != last || (!printed && snap.state == ViewerState::WaitingApproval && !snap.sas.empty())) {
            last = snap.state;
            if (snap.state == ViewerState::WaitingApproval) {
                std::printf("In attesa che l'altro computer accetti. Codice di controllo: %s (deve essere uguale li').\n", snap.sas.c_str());
                printed = true;
            } else if (snap.state == ViewerState::Active) {
                std::printf("Collegato a %s%s. Chiudi la finestra per uscire.\n", snap.peerName.c_str(),
                            session->canControl() ? "" : " (solo vista)");
                window = std::make_unique<ViewerWindow>(session, session->canControl());
                if (!window->open("FeliDesk - " + snap.peerName)) {
                    std::fprintf(stderr, "non c'e' uno schermo su cui aprire la finestra (DISPLAY)\n");
                    session->disconnect();
                    return 1;
                }
                ViewerWindow* w = window.get();
                session->receiver().setOutput([w] { w->frameReady(); });
            } else if (snap.state == ViewerState::Reconnecting) {
                std::puts("Collegamento perso: provo a riprendere...");
            } else if (snap.state == ViewerState::Ended) {
                std::printf("Sessione finita: %s.\n", endText(snap.endReason));
                break;
            }
        }
        if (window && !window->pump()) {
            std::puts("Finestra chiusa: mi scollego.");
            session->disconnect();
            sleepMs(300);
            break;
        }
        sleepMs(window ? 4 : 100);
    }
    session->receiver().clearOutput();
    window.reset();
    engine.shutdown();
    return 0;
}

}  // namespace

#ifdef FD_WITH_GUI
// No command (or only --data / --minimized): the window of the program
static bool wantsWindow(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--minimized") continue;
        if (a == "--data" && i + 1 < argc) {
            ++i;
            continue;
        }
        return false;
    }
    return true;
}

static int runWindow(int argc, char** argv) {
    std::setlocale(LC_CTYPE, "");  // the text of the terminal and of the files is UTF-8
    ui::AppOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--minimized") options.minimized = true;
        else if (a == "--data") {
            options.dataDirectory = argv[++i];
            options.customData = true;
        }
    }
    if (options.dataDirectory.empty()) options.dataDirectory = xdgDir("XDG_CONFIG_HOME", ".config") / "FeliDesk";
    std::error_code ec;
    fs::create_directories(options.dataDirectory, ec);
    ::chmod(options.dataDirectory.c_str(), 0700);
    if (!std::getenv("DISPLAY")) {
        std::fputs("Nessuno schermo grafico (DISPLAY manca). Dal terminale: felidesk host | view ID | config | server\n", stderr);
        return 1;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    XSetIOErrorHandler([](::Display*) -> int {
        std::fputs("\nlo schermo X non risponde piu' (il server X e' stato chiuso): esco.\n", stderr);
        _exit(1);
    });
    signal(SIGPIPE, SIG_IGN);
    // closed from the terminal or by the session manager: the program ends the way it does when asked to
    struct sigaction sa{};
    sa.sa_handler = [](int) { ui::App::get().quit(); };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    return ui::App::get().run(options);
}
#endif

int main(int argc, char** argv) {
#ifdef FD_WITH_GUI
    // "felidesk stop [--data DIR]": ends the session on this computer, to be given to a key of the desktop
    if (argc >= 2 && std::string(argv[1]) == "stop") {
        const fs::path data = argc >= 4 && std::string(argv[2]) == "--data" ? fs::path(argv[3])
                                                                            : xdgDir("XDG_CONFIG_HOME", ".config") / "FeliDesk";
        if (ui::stopRunningSession(data)) return 0;
        std::fputs("FeliDesk non e' aperto.\n", stderr);
        return 1;
    }
#endif
    x11::initThreads();  // before anything else of Xlib, with the handler of what the X server refuses
#ifdef FD_WITH_GUI
    if (wantsWindow(argc, argv)) return runWindow(argc, argv);
#endif
    Options o;
    if (!parse(argc, argv, o) || o.command == "--help" || o.command == "help") {
        usage();
        return o.command == "--help" || o.command == "help" ? 0 : 2;
    }
    if (o.command != "host" && o.command != "view" && o.command != "server" && o.command != "config") {
        usage();
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // lines appear as they are written, also into a file or a pipe
    // if the X server goes away Xlib would exit from inside whatever thread noticed, with objects still alive:
    // leave at once instead, with a word on why
    XSetIOErrorHandler([](::Display*) -> int {
        std::fputs("\nlo schermo X non risponde piu' (il server X e' stato chiuso): esco.\n", stderr);
        _exit(1);
    });
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    const fs::path data = o.data.empty() ? xdgDir("XDG_CONFIG_HOME", ".config") / "FeliDesk" : fs::path(o.data);
    std::error_code ec;
    fs::create_directories(data, ec);
    ::chmod(data.c_str(), 0700);
    logInit(data / "felidesk.log", false);
    try {
        Engine engine(data);
        applyOptions(engine, o);
        if (o.command == "config") {
            const Settings s = engine.config().settings();
            std::printf("Nome: %s\nServer: %s\nChiave del server: %s\nID: %s\nCartella dei dati: %s\n", s.deviceName.c_str(),
                        s.serverUrl.empty() ? "(nessuno)" : s.serverUrl.c_str(), s.serverKey.empty() ? "(nessuna)" : "impostata",
                        spaced(engine.myId()).c_str(), pathUtf8(data).c_str());
            return 0;
        }
        if (o.command == "host") return runHost(engine);
        if (o.command == "server") return runServer(engine);
        return runView(engine, o);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "errore: %s\n", e.what());
        return 1;
    }
}
