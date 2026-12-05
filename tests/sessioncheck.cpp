// A whole remote session on Linux in one process, against an X server (for example Xvfb): two
// engines, a rendezvous server, authentication, approval, video of the real screen, mouse and
// keyboard applied to it, chat, files and the shared folder.
//
//   Xvfb :77 -screen 0 1280x720x24 &
//   DISPLAY=:77 felidesk_sessioncheck
// the project's headers first: Xlib defines macros (None, Bool, Status ...) that other headers must not see
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <thread>

#include "core/log.h"
#include "files/share.h"
#include "session/engine.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

using namespace fd;

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what, int line) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("[FAIL] line %d: %s\n", line, what);
        std::fflush(stdout);
    }
}
#define CHECK(x) check((x), #x, __LINE__)
#define REQUIRE(x)                                                \
    do {                                                          \
        if (!(x)) {                                               \
            check(false, #x, __LINE__);                           \
            throw std::runtime_error("required: " #x);            \
        }                                                         \
        check(true, #x, __LINE__);                                \
    } while (0)

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

template <class F>
bool waitFor(F&& done, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (done()) return true;
        sleepMs(10);
    }
    return done();
}

fs::path tempRoot() {
    static const fs::path root = [] {
        std::random_device rd;
        fs::path p = fs::temp_directory_path() / ("felidesk-sessioncheck-" + std::to_string(rd()));
        fs::create_directories(p);
        return p;
    }();
    return root;
}

// What the screen shows: a window with a block that moves, so that the video has something to send.
struct Screen {
    ::Display* x = XOpenDisplay(nullptr);
    Window win = 0;
    std::atomic<bool> stop{false};
    std::thread thread;
    Screen() {
        win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, DisplayWidth(x, 0), DisplayHeight(x, 0), 0, 0, 0x203040);
        XSetWindowAttributes a{};
        a.override_redirect = True;
        XChangeWindowAttributes(x, win, CWOverrideRedirect, &a);
        XMapRaised(x, win);
        XSync(x, False);
        thread = std::thread([this] {
            GC gc = XCreateGC(x, win, 0, nullptr);
            int step = 0;
            while (!stop) {
                XSetForeground(x, gc, 0xF0A030);
                XFillRectangle(x, win, gc, 40 + (step * 11) % 1000, 60 + (step * 7) % 500, 180, 100);
                XSetForeground(x, gc, 0x203040);
                XFillRectangle(x, win, gc, 40 + ((step - 3) * 11) % 1000, 60 + ((step - 3) * 7) % 500, 180, 100);
                XSync(x, False);
                ++step;
                sleepMs(16);
            }
            XFreeGC(x, gc);
        });
    }
    ~Screen() {
        stop = true;
        if (thread.joinable()) thread.join();
        if (x) XCloseDisplay(x);
    }
};

struct Pair {
    std::unique_ptr<Engine> host, viewer;
    std::atomic<int> frames{0};
    std::atomic<int> locks{0};  // times a computer asked to be locked: none of them really is
    uint16_t port = 0;

    static std::unique_ptr<Pair> create(const std::string& name, const std::function<void(Settings&)>& hostTweak = {}) {
        auto p = std::make_unique<Pair>();
        const fs::path dir = tempRoot() / name;
        p->port = static_cast<uint16_t>(23000 + crypto::randomBelow(2000));
        p->host = std::make_unique<Engine>(dir / "host");
        p->viewer = std::make_unique<Engine>(dir / "viewer");
        p->host->setLocker([raw = p.get()] { ++raw->locks; });
        p->viewer->setLocker([raw = p.get()] { ++raw->locks; });
        p->host->config().update([&](Settings& s) {
            s.hostServer = true;
            s.serverPort = p->port;
            s.stunServer = "";
            s.deviceName = "Host di prova";
            s.syncClipboard = false;
            s.renewCodeAfterSession = false;
            s.downloadDir = pathUtf8(dir / "host-downloads");
            if (hostTweak) hostTweak(s);
        });
        p->host->start();
        if (!waitFor([&] { return p->host->network().status == net::ServerStatus::Online; }, 8000)) return p;
        const std::string key = p->host->config().settings().serverKey;
        p->viewer->config().update([&](Settings& s) {
            s.serverUrl = "127.0.0.1:" + std::to_string(p->port);
            s.serverKey = key;
            s.stunServer = "";
            s.deviceName = "Viewer di prova";
            s.syncClipboard = false;
            s.playAudio = false;
            s.downloadDir = pathUtf8(dir / "viewer-downloads");
        });
        p->viewer->start();
        waitFor([&] { return p->viewer->network().status == net::ServerStatus::Online; }, 8000);
        return p;
    }
    bool online() const {
        return host->network().status == net::ServerStatus::Online && viewer->network().status == net::ServerStatus::Online;
    }
    std::shared_ptr<ViewerSession> connect(AuthMethod method, const std::string& secret) {
        std::string error;
        auto s = viewer->connect({host->myId(), method, secret, false}, error);
        if (s)
            s->receiver().setOutput([this] { ++frames; });
        else
            std::printf("    connect error: %s\n", error.c_str());
        return s;
    }
    ~Pair() {
        for (auto& v : viewer ? viewer->viewers() : std::vector<std::shared_ptr<ViewerSession>>{}) v->receiver().clearOutput();
        viewer.reset();
        host.reset();
    }
};

bool waitState(const std::shared_ptr<ViewerSession>& v, ViewerState state, unsigned ms = 20000) {
    const bool ok = waitFor([&] {
        const auto s = v->snapshot().state;
        return s == state || (state != ViewerState::Ended && s == ViewerState::Ended);
    }, static_cast<int>(ms));
    const auto snap = v->snapshot();
    if (snap.state != state) std::printf("    viewer state %d, reason '%s'\n", static_cast<int>(snap.state), snap.endReason.c_str());
    return ok && snap.state == state;
}

bool waitHost(Engine& e, HostState state, unsigned ms = 20000) {
    return waitFor([&] {
        auto h = e.hostSession();
        return h && h->snapshot().state == state;
    }, static_cast<int>(ms));
}

bool waitNoHost(Engine& e, unsigned ms = 10000) {
    return waitFor([&] { return !e.hostSession(); }, static_cast<int>(ms));
}

std::string text(const fs::path& p) {
    const auto raw = readFile(p);
    return raw ? std::string(raw->begin(), raw->end()) : std::string("<missing>");
}

void testApproval() {
    auto pair = Pair::create("approval");
    REQUIRE(pair->online());
    std::string error;
    auto nobody = pair->viewer->connect({"100000001", AuthMethod::Ask, "", false}, error);
    REQUIRE(nobody != nullptr);
    CHECK(waitState(nobody, ViewerState::Ended));
    CHECK(nobody->snapshot().endReason == "offline");
    CHECK(!pair->viewer->connect({"12345", AuthMethod::Ask, "", false}, error) && error == "badid");
    CHECK(!pair->viewer->connect({pair->viewer->myId(), AuthMethod::Ask, "", false}, error) && error == "self");

    // a request the owner turns down: nothing is streamed
    auto v = pair->connect(AuthMethod::Ask, "");
    REQUIRE(v != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    REQUIRE(waitState(v, ViewerState::WaitingApproval));
    CHECK(v->snapshot().sas == pair->host->hostSession()->snapshot().sas);
    CHECK(!v->snapshot().sas.empty());
    CHECK(pair->frames == 0);
    pair->host->hostSession()->reject();
    CHECK(waitState(v, ViewerState::Ended));
    CHECK(v->snapshot().endReason == "declined");
    CHECK(waitNoHost(*pair->host));

    // accepted for viewing only
    Screen screen;
    auto w = pair->connect(AuthMethod::Ask, "");
    REQUIRE(w != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    const Permissions viewOnly{true, false, false, false, false};
    pair->host->hostSession()->approve(viewOnly, false);
    REQUIRE(waitState(w, ViewerState::Active));
    CHECK(w->snapshot().permissions == viewOnly);
    CHECK(!w->canControl());
    CHECK(waitFor([&] { return pair->frames > 20; }, 10000));
    // files are refused without permission
    const fs::path sample = tempRoot() / "approval" / "x.txt";
    writeFileAtomic(sample, "x", 1);
    w->transfers()->sendPaths({sample});
    sleepMs(500);
    CHECK(w->transfers()->transfers().empty());
    // the owner changes permissions while it runs
    pair->host->hostSession()->setPermissions({true, true, false, true, false});
    CHECK(waitFor([&] { return w->canControl() && w->snapshot().permissions.files; }, 5000));
    // the owner ends the session
    pair->host->disconnectIncoming();
    CHECK(waitState(w, ViewerState::Ended));
    CHECK(w->snapshot().endReason == "closed");
    CHECK(waitNoHost(*pair->host));

    // the viewer ends it: the host must hear it at once, not wait for the viewer to come back
    auto x = pair->connect(AuthMethod::Ask, "");
    REQUIRE(x != nullptr);
    REQUIRE(waitHost(*pair->host, HostState::AwaitingApproval));
    pair->host->hostSession()->approve(viewOnly, false);
    REQUIRE(waitState(x, ViewerState::Active));
    REQUIRE(waitHost(*pair->host, HostState::Active));
    x->disconnect();
    CHECK(waitState(x, ViewerState::Ended));
    CHECK(waitNoHost(*pair->host, 4000));
}

void testCodeAndVideo() {
    auto pair = Pair::create("code", [](Settings& s) { s.codeSkipsApproval = true; });
    REQUIRE(pair->online());
    auto wrong = pair->connect(AuthMethod::Code, "ZZZZZZ");
    REQUIRE(wrong != nullptr);
    CHECK(waitState(wrong, ViewerState::Ended));
    CHECK(wrong->snapshot().endReason == "badcode");
    CHECK(waitNoHost(*pair->host));
    CHECK(pair->frames == 0);

    Screen screen;
    auto v = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(v != nullptr);
    REQUIRE(waitState(v, ViewerState::Active));
    REQUIRE(waitHost(*pair->host, HostState::Active));
    auto h = pair->host->hostSession();
    CHECK(h->snapshot().codeVerified);
    CHECK(waitFor([&] { return pair->frames > 40; }, 15000));
    sleepMs(2500);
    const auto stats = v->receiver().stats();
    const auto host = h->snapshot().video;
    const auto peer = v->peerStats();
    std::printf("    video %dx%d, %.1f fps, %.0f kbit/s, latency %.1f ms, decode %.2f ms (%s)\n", stats.width, stats.height,
                stats.fps, stats.kbps, stats.latencyMs, stats.decodeMs, stats.hardwareDecoder ? "hardware" : "software");
    std::printf("    host: %s, %s, encode %.2f ms, target %d kbit/s; route %s/%s, rtt %d ms\n", host.encoder.c_str(),
                host.capture.c_str(), host.encodeMs, host.targetKbps, peer.localType.c_str(), peer.remoteType.c_str(), v->roundTripMs());
    CHECK(stats.fps > 10);
    CHECK(stats.width > 0 && stats.height > 0);
    CHECK(!peer.relayed);
    CHECK(!v->snapshot().monitors.empty());
    CHECK(waitFor([&] { return v->cursor().shapeSerial > 0; }, 3000));
    CHECK(host.encoder == "OpenH264" || host.encoder == "NVENC (NVIDIA)");  // the card's, where there is one

    // the picture is the screen: not blank, and the background colour is there
    bool varied = false, background = false;
    v->receiver().withFrame([&](const video::Image& img) {
        int lo = 255, hi = 0;
        for (int y = 0; y < img.height; y += 7)
            for (int x = 0; x < img.width; x += 7) {
                const int g = img.plane[0][static_cast<size_t>(y) * img.stride[0] + x * 4 + 1];
                lo = std::min(lo, g);
                hi = std::max(hi, g);
            }
        varied = hi - lo > 40;
        const uint8_t* p = img.plane[0].data() + static_cast<size_t>(img.height - 10) * img.stride[0] + (img.width - 10) * 4;
        background = std::abs(p[0] - 0x40) < 14 && std::abs(p[1] - 0x30) < 14 && std::abs(p[2] - 0x20) < 14;
    });
    CHECK(varied);
    CHECK(background);

    // chat, both ways
    auto hostSession = pair->host->hostSession();
    v->sendChat("ciao dall'altra parte");
    CHECK(waitFor([&] { return hostSession->chat().size() == 1 && !hostSession->chat()[0].mine; }, 3000));
    hostSession->sendChat("ricevuto àèìòù 日本");
    CHECK(waitFor([&] { return v->chat().size() == 2 && v->chat()[1].text == "ricevuto àèìòù 日本"; }, 3000));
    CHECK(pair->locks == 0);
}

void testInput() {
    auto pair = Pair::create("input", [](Settings& s) {
        s.codeSkipsApproval = true;
        s.defaultPermissions = {true, true, false, false, false};  // screen and input
    });
    REQUIRE(pair->online());
    Screen screen;
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    REQUIRE(waitFor([&] { return session->canControl() && !session->snapshot().monitors.empty(); }, 5000));
    // let the host pipeline report its monitor
    REQUIRE(waitFor([&] { return pair->frames > 5; }, 10000));

    // a window of the screen that hears what is injected
    ::Display* x = XOpenDisplay(nullptr);
    XSetWindowAttributes attributes{};
    attributes.override_redirect = True;
    attributes.background_pixel = 0xFFFFFF;
    attributes.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask | PointerMotionMask;
    const int sw = DisplayWidth(x, 0), sh = DisplayHeight(x, 0);
    Window win = XCreateWindow(x, DefaultRootWindow(x), 200, 200, 400, 300, 0, CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &attributes);
    XMapRaised(x, win);
    XSetInputFocus(x, win, RevertToParent, CurrentTime);
    XSync(x, False);
    sleepMs(300);
    auto next = [&](int type, XEvent& ev) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < end) {
            XSync(x, False);
            while (XPending(x)) {
                XNextEvent(x, &ev);
                if (ev.type == MappingNotify) XRefreshKeyboardMapping(&ev.xmapping);
                if (ev.type == type) return true;
            }
            sleepMs(5);
        }
        return false;
    };
    auto normal = [&](int px, int py, InputEvent& e) {
        e.x = static_cast<uint16_t>(px * 65535.0 / (sw - 1) + 0.5);
        e.y = static_cast<uint16_t>(py * 65535.0 / (sh - 1) + 0.5);
    };
    auto drain = [&] {
        sleepMs(100);
        XSync(x, False);
        XEvent ev;
        while (XPending(x)) XNextEvent(x, &ev);
    };
    drain();

    // the mouse
    InputEvent e{};
    e.type = static_cast<uint8_t>(InputType::MouseMove);
    normal(397, 351, e);
    session->sendInput(e);
    sleepMs(200);
    Window r, c;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    XQueryPointer(x, DefaultRootWindow(x), &r, &c, &rx, &ry, &wx, &wy, &mask);
    CHECK(std::abs(rx - 397) <= 1 && std::abs(ry - 351) <= 1);
    drain();
    InputEvent click{};
    click.type = static_cast<uint8_t>(InputType::MouseButton);
    click.data = 0;
    click.flags = kInputDown | kInputHasPosition;
    normal(397, 351, click);
    session->sendInput(click);
    XEvent ev;
    CHECK(next(ButtonPress, ev) && ev.xbutton.button == 1 && ev.xbutton.window == win);
    click.flags = 0;
    session->sendInput(click);
    CHECK(next(ButtonRelease, ev) && ev.xbutton.button == 1);
    InputEvent wheel{};
    wheel.type = static_cast<uint8_t>(InputType::Wheel);
    wheel.data = 120;
    session->sendInput(wheel);
    CHECK(next(ButtonPress, ev) && ev.xbutton.button == 4);
    drain();

    // keys by scan code: "a", then Shift+"a", then the arrow Up (extended)
    auto key = [&](uint16_t scan, bool extended, bool down) {
        InputEvent k{};
        k.type = static_cast<uint8_t>(InputType::Key);
        k.scan = scan;
        k.flags = static_cast<uint8_t>((down ? kInputDown : 0) | (extended ? kInputExtended : 0));
        session->sendInput(k);
    };
    auto symbol = [&](XEvent& event) {
        char buf[8];
        KeySym s = NoSymbol;
        XLookupString(&event.xkey, buf, sizeof buf, &s, nullptr);
        return s;
    };
    key(0x1E, false, true);
    CHECK(next(KeyPress, ev) && symbol(ev) == XK_a);
    key(0x1E, false, false);
    drain();
    key(0x2A, false, true);
    key(0x1E, false, true);
    bool upper = false;
    while (next(KeyPress, ev)) {
        if (ev.xkey.keycode == 38) {
            upper = symbol(ev) == XK_A;
            break;
        }
    }
    CHECK(upper);
    key(0x1E, false, false);
    key(0x2A, false, false);
    drain();
    key(0x48, true, true);
    CHECK(next(KeyPress, ev) && symbol(ev) == XK_Up);
    key(0x48, true, false);
    drain();
    // a key sent by meaning only (no scan code): the virtual key of "b"
    InputEvent byMeaning{};
    byMeaning.type = static_cast<uint8_t>(InputType::Key);
    byMeaning.vk = 'B';
    byMeaning.flags = kInputDown;
    session->sendInput(byMeaning);
    CHECK(next(KeyPress, ev) && symbol(ev) == XK_b);
    byMeaning.flags = 0;
    session->sendInput(byMeaning);
    drain();
    // text, whatever the layout: a letter with an accent, and a character outside the basic plane in two halves
    InputEvent typed{};
    typed.type = static_cast<uint8_t>(InputType::Text);
    typed.flags = kInputDown;
    typed.data = static_cast<int16_t>(0x00E8);
    session->sendInput(typed);
    CHECK(next(KeyPress, ev) && symbol(ev) == XK_egrave);
    typed.data = static_cast<int16_t>(0xD83D);
    session->sendInput(typed);
    typed.data = static_cast<int16_t>(0xDE00);
    session->sendInput(typed);
    bool emoji = false;
    while (next(KeyPress, ev)) {
        if (symbol(ev) == 0x01000000u + 0x1F600) {
            emoji = true;
            break;
        }
    }
    CHECK(emoji);
    drain();
    // a release that is lost on the way: the viewer holds nothing and moves about, and the other side lets go
    click.flags = kInputDown | kInputHasPosition;
    session->sendInput(click);
    CHECK(next(ButtonPress, ev) && ev.xbutton.button == 1);
    session->forgetHeldButtons();
    InputEvent wander{};
    wander.type = static_cast<uint8_t>(InputType::MouseMove);
    bool letGo = false;
    for (int i = 0; i < 120 && !letGo; ++i) {
        normal(400 + i % 40, 360, wander);
        session->sendInput(wander);
        sleepMs(50);
        XSync(x, False);
        while (XPending(x)) {
            XNextEvent(x, &ev);
            letGo = letGo || (ev.type == ButtonRelease && ev.xbutton.button == 1);
        }
    }
    CHECK(letGo);
    drain();
    // a key left down is let go when the session ends
    key(0x1E, false, true);
    CHECK(next(KeyPress, ev));
    pair->host->disconnectIncoming();
    CHECK(waitState(session, ViewerState::Ended));
    bool released = false;
    while (next(KeyRelease, ev)) {
        if (ev.xkey.keycode == 38) {
            released = true;
            break;
        }
    }
    CHECK(released);
    XDestroyWindow(x, win);
    XCloseDisplay(x);
}

void testFilesAndSharing() {
    auto pair = Pair::create("share");
    REQUIRE(pair->online());
    const fs::path root = tempRoot() / "share" / "world";
    const fs::path shared = root / "shared", outside = root / "outside";
    fs::create_directories(shared / "sub");
    fs::create_directories(outside);
    auto write = [](const fs::path& p, const std::string& t) { return writeFileAtomic(p, t.data(), t.size()); };
    write(shared / "a.txt", "alpha");
    write(shared / "sub" / "b.txt", "beta");
    write(outside / "secret.txt", "secret");
    std::error_code ec;
    fs::create_directory_symlink(outside, shared / "door", ec);  // a link inside the shared folder that points out of it
    REQUIRE(!ec);

    const fs::path data = pair->host->config().directory();
    CHECK(files::shareableFolder(shared, data));
    for (const fs::path& refused : {fs::path("/"), fs::path("/etc"), fs::path("/usr/lib"), data, data.parent_path(), shared / "a.txt", fs::path()})
        CHECK(!files::shareableFolder(refused, data));
    CHECK(files::resolveShared(shared, "share:sub/b.txt").has_value());
    for (const char* escape : {"share:..", "share:../outside/secret.txt", "share:door", "share:door/secret.txt", "share:sub/../../outside", "sub/b.txt"})
        CHECK(!files::resolveShared(shared, escape).has_value());

    pair->host->config().update([&](Settings& s) {
        s.codeSkipsApproval = true;
        s.sharedFolder = pathUtf8(shared);
        s.defaultPermissions = {true, false, false, false, false, true};
    });
    auto session = pair->connect(AuthMethod::Code, pair->host->temporaryCode());
    REQUIRE(session != nullptr);
    REQUIRE(waitState(session, ViewerState::Active));
    CHECK(session->snapshot().permissions.shared && !session->snapshot().permissions.files);
    REQUIRE(waitFor([&] { return session->transfers() != nullptr; }, 3000));
    auto manager = session->transfers();
    auto hostSession = pair->host->hostSession();
    const fs::path own = hostSession->localFolder();
    CHECK(own.parent_path() == shared && fs::is_directory(own));
    // chat attachments land in the Chat folder of the session folder, which for the host lies inside the shared folder
    static const uint8_t kPng[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0x0D, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1,
                                   8, 6, 0, 0, 0, 0x1F, 0x15, 0xC4, 0x89, 0, 0, 0, 0x0D, 'I', 'D', 'A', 'T', 0x78, 0x9C, 0x63, 0xF8, 0xFF,
                                   0xFF, 0x3F, 0, 0x05, 0xFE, 0x02, 0xFE, 0xA7, 0x35, 0x81, 0x84, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE,
                                   0x42, 0x60, 0x82};
    const Bytes png(kPng, kPng + sizeof kPng);
    const fs::path photo = tempRoot() / "share" / "photo.png";
    writeFileAtomic(photo, png.data(), png.size());
    CHECK(session->sendChatFile(photo));  // a picture is taken at once
    CHECK(waitFor([&] { return readFile(own / "Chat" / "photo.png") == png; }, 8000));
    CHECK(waitFor([&] { return hostSession->chat().size() == 1 && hostSession->unreadChat() == 1; }, 3000));
    CHECK(session->chat().size() == 1 && session->chat()[0].file != 0);
    // anything else waits until the owner agrees
    const fs::path mine = tempRoot() / "share" / "upload.txt";
    write(mine, "from the viewer");
    CHECK(session->sendChatFile(mine));
    CHECK(waitFor([&] { return hostSession->chat().size() == 2; }, 5000));
    sleepMs(800);
    CHECK(!fs::exists(own / "Chat" / "upload.txt"));
    if (hostSession->chat().size() == 2) {
        const auto offered = hostSession->chat()[1];
        CHECK(offered.text == "upload.txt" && !offered.mine);
        hostSession->transfers()->respond(offered.file, true);
        CHECK(waitFor([&] { return text(own / "Chat" / "upload.txt") == "from the viewer"; }, 8000));
    }
    // and a picture the host sends arrives in the viewer's folder
    CHECK(hostSession->sendChatFile(photo));
    const fs::path got = session->localFolder();
    CHECK(waitFor([&] { return readFile(got / "Chat" / "photo.png") == png; }, 8000));
    CHECK(!session->sendChatFile(shared));  // folders are not attachments
    CHECK(!fs::exists(shared / "photo.png"));
    // a file of the shared folder, not of the session folder, is not offered
    write(shared / "private.txt", "not for the session");
    CHECK(!files::resolveShared(own, "share:../private.txt").has_value());
    pair->host->disconnectIncoming();
    CHECK(waitState(session, ViewerState::Ended));
}
}  // namespace

int main() {
    ::Display* probe = XOpenDisplay(nullptr);
    if (!probe) {
        std::printf("no X server to check against (is DISPLAY set?)\n");
        return 2;
    }
    XCloseDisplay(probe);
    logInit(tempRoot() / "sessioncheck.log");
    const std::pair<const char*, void (*)()> tests[] = {
        {"approval", testApproval},
        {"code-and-video", testCodeAndVideo},
        {"input", testInput},
        {"files-and-sharing", testFilesAndSharing},
    };
    int run = 0;
    for (const auto& [name, fn] : tests) {
        std::printf("[ RUN  ] %s\n", name);
        std::fflush(stdout);
        const int before = gFailures;
        const uint64_t start = steadyMs();
        try {
            fn();
        } catch (const std::exception& e) {
            ++gFailures;
            std::printf("    FAILED with exception: %s\n", e.what());
        }
        std::printf("[ %s ] %s (%.1f s)\n", gFailures == before ? " OK " : "FAIL", name, (steadyMs() - start) / 1000.0);
        std::fflush(stdout);
        ++run;
    }
    std::printf("\n%d tests, %d checks, %d failures\nlog: %s\n", run, gChecks, gFailures,
                pathUtf8(tempRoot() / "sessioncheck.log").c_str());
    return gFailures ? 1 : 0;
}
