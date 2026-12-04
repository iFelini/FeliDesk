// Checks of screen capture and remote input on X11, against a real X server (for example Xvfb):
// windows are made, captured and clicked on, and what arrives is read back from the X server.
//
//   Xvfb :77 -screen 0 1280x720x24 &
//   DISPLAY=:77 felidesk_x11check
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "input/remote_guard.h"
#include "x11/x11_display.h"

// Xlib last: its macros must not reach the headers above
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

using namespace fd;

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::printf("[FAIL] %s\n", what);
    }
}
#define CHECK(x) check((x), #x)

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The next event of a kind, or false after a second.
bool waitEvent(::Display* x, int type, XEvent& ev) {
    const double end = nowMs() + 1000;
    while (nowMs() < end) {
        XSync(x, False);
        while (XPending(x)) {
            XNextEvent(x, &ev);
            // a program that is told the keyboard mapping changed reads it again, as every program does
            if (ev.type == MappingNotify) XRefreshKeyboardMapping(&ev.xmapping);
            if (ev.type == type) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

void drain(::Display* x) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    XSync(x, False);
    XEvent ev;
    while (XPending(x)) XNextEvent(x, &ev);
}

// B, G, R of a pixel
bool pixelIs(const video::Image& img, int x, int y, int b, int g, int r) {
    const uint8_t* p = img.plane[0].data() + static_cast<size_t>(y) * img.stride[0] + x * 4;
    return p[0] == b && p[1] == g && p[2] == r && p[3] == 255;
}

KeySym keysymOf(XKeyEvent& key) {
    char buf[8];
    KeySym sym = NoSymbol;
    XLookupString(&key, buf, sizeof buf, &sym, nullptr);
    return sym;
}
}  // namespace

int main() {
    auto d = x11::Display::open();
    if (!d) {
        std::printf("no X server to check against (is DISPLAY set?)\n");
        return 2;
    }
    ::Display* x = XOpenDisplay(nullptr);  // another connection: what a program on the screen sees
    CHECK(x != nullptr);
    if (!x) return 2;
    const int screen = DefaultScreen(x);
    const Window root = RootWindow(x, screen);

    // ---- monitors
    const auto monitors = d->monitors();
    CHECK(!monitors.empty());
    CHECK(monitors[0].primary && monitors[0].width > 0 && monitors[0].height > 0);
    std::printf("monitors: %zu, the first %s %dx%d at %d,%d\n", monitors.size(), monitors[0].name.c_str(),
                monitors[0].width, monitors[0].height, monitors[0].x, monitors[0].y);
    const x11::Monitor mon = monitors[0];

    // ---- a window of a known colour, seen by the capture
    XSetWindowAttributes attributes{};
    attributes.override_redirect = True;
    attributes.background_pixel = 0xFF0000;  // red
    attributes.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask | PointerMotionMask;
    Window win = XCreateWindow(x, root, mon.x + 100, mon.y + 50, 200, 100, 0, CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &attributes);
    XMapRaised(x, win);
    XSync(x, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    video::Image shot;
    CHECK(d->capture(mon, shot));
    CHECK(shot.width == mon.width && shot.height == mon.height);
    CHECK(pixelIs(shot, 150, 100, 0, 0, 255));       // inside: red
    CHECK(pixelIs(shot, 299, 149, 0, 0, 255));       // its last pixel
    CHECK(!pixelIs(shot, 300, 150, 0, 0, 255));      // just outside
    CHECK(!pixelIs(shot, 99, 49, 0, 0, 255));

    XMoveWindow(x, win, mon.x + 400, mon.y + 300);
    XSync(x, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(d->capture(mon, shot));
    CHECK(pixelIs(shot, 450, 350, 0, 0, 255));
    CHECK(!pixelIs(shot, 150, 100, 0, 0, 255));      // it left the old place

    // speed of the capture of the whole screen
    const double start = nowMs();
    const int rounds = 40;
    bool allOk = true;
    for (int i = 0; i < rounds; ++i) allOk &= d->capture(mon, shot);
    CHECK(allOk);
    std::printf("capture of %dx%d: %.1f ms per picture\n", mon.width, mon.height, (nowMs() - start) / rounds);

    // ---- the pointer's picture
    x11::CursorImage cursor;
    CHECK(d->cursor(cursor));
    CHECK(cursor.width > 0 && cursor.height > 0 && cursor.pixels.size() == static_cast<size_t>(cursor.width) * cursor.height * 4);
    bool anyVisible = false;
    for (size_t i = 3; i < cursor.pixels.size(); i += 4) anyVisible |= cursor.pixels[i] != 0;
    CHECK(anyVisible);

    // ---- mouse
    drain(x);
    d->movePointer(mon.x + 450, mon.y + 350);
    XSync(x, False);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Window r1, c1;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    XQueryPointer(x, root, &r1, &c1, &rx, &ry, &wx, &wy, &mask);
    CHECK(rx == mon.x + 450 && ry == mon.y + 350);
    CHECK(c1 == win);  // the pointer is over the window
    drain(x);

    XEvent ev;
    const struct {
        int protocol, expected;
    } buttons[] = {{0, 1}, {1, 3}, {2, 2}, {3, 8}, {4, 9}};
    for (const auto& b : buttons) {
        d->button(b.protocol, true);
        CHECK(waitEvent(x, ButtonPress, ev) && static_cast<int>(ev.xbutton.button) == b.expected);
        CHECK(ev.xbutton.window == win && ev.xbutton.x == 50 && ev.xbutton.y == 50);
        CHECK(d->buttonsHeld());
        d->button(b.protocol, false);
        CHECK(waitEvent(x, ButtonRelease, ev) && static_cast<int>(ev.xbutton.button) == b.expected);
        CHECK(!d->buttonsHeld());
    }
    d->wheel(120, false);
    CHECK(waitEvent(x, ButtonPress, ev) && ev.xbutton.button == 4);  // up
    drain(x);
    d->wheel(-240, false);
    int down = 0;
    while (waitEvent(x, ButtonPress, ev) && ev.xbutton.button == 5) {
        ++down;
        if (down == 2) break;
    }
    CHECK(down == 2);  // two notches down
    drain(x);
    d->wheel(120, true);
    CHECK(waitEvent(x, ButtonPress, ev) && ev.xbutton.button == 7);  // right
    drain(x);
    // a button left pressed is let go by releaseAll
    d->button(0, true);
    CHECK(waitEvent(x, ButtonPress, ev));
    d->releaseAll();
    CHECK(waitEvent(x, ButtonRelease, ev) && ev.xbutton.button == 1 && !d->buttonsHeld());
    drain(x);

    // ---- keyboard
    XSetInputFocus(x, win, RevertToParent, CurrentTime);
    XSync(x, False);
    drain(x);
    d->key(30, true);  // KEY_A
    CHECK(waitEvent(x, KeyPress, ev) && keysymOf(ev.xkey) == XK_a && ev.xkey.keycode == 38);
    d->key(30, false);
    CHECK(waitEvent(x, KeyRelease, ev));
    drain(x);
    d->key(42, true);  // left Shift
    d->key(30, true);
    bool shifted = false;
    while (waitEvent(x, KeyPress, ev)) {
        if (ev.xkey.keycode == 38) {
            shifted = keysymOf(ev.xkey) == XK_A && (ev.xkey.state & ShiftMask);
            break;
        }
    }
    CHECK(shifted);
    d->key(30, false);
    d->key(42, false);
    drain(x);
    d->key(103, true);  // KEY_UP
    CHECK(waitEvent(x, KeyPress, ev) && keysymOf(ev.xkey) == XK_Up);
    d->key(103, false);
    drain(x);
    d->key(28, true);  // Enter
    CHECK(waitEvent(x, KeyPress, ev) && keysymOf(ev.xkey) == XK_Return);
    d->key(28, false);
    drain(x);
    d->key(30, true);
    CHECK(waitEvent(x, KeyPress, ev));
    d->releaseAll();  // a key left down is let go
    CHECK(waitEvent(x, KeyRelease, ev) && ev.xkey.keycode == 38);
    drain(x);
    d->key(0, true);  // nothing
    d->key(9999, true);

    // ---- characters typed whatever the layout
    int perKey = 0;
    int minKey = 0, maxKey = 0;
    XDisplayKeycodes(x, &minKey, &maxKey);
    KeySym* before = XGetKeyboardMapping(x, static_cast<KeyCode>(minKey), maxKey - minKey + 1, &perKey);
    std::vector<KeySym> mappingBefore(before, before + static_cast<size_t>(maxKey - minKey + 1) * perKey);
    XFree(before);
    const struct {
        char32_t character;
        KeySym expected;
    } typed[] = {{U'z', XK_z}, {char32_t(0xE8), XK_egrave}, {char32_t(0x65E5), 0x01000000u + 0x65E5}, {char32_t(0x1F600), 0x01000000u + 0x1F600}};
    for (const auto& t : typed) {
        drain(x);
        d->typeCharacter(t.character);
        bool got = false;
        while (waitEvent(x, KeyPress, ev)) {
            if (keysymOf(ev.xkey) == t.expected) {
                got = true;
                break;
            }
        }
        check(got, "a typed character arrives as its own key");
    }
    drain(x);
    // the same character again uses the key already lent: nothing changes in the mapping meanwhile
    d->typeCharacter(U'z');
    d->typeCharacter(char32_t(0xE8));
    d->releaseAll();  // gives the lent keys back
    drain(x);
    KeySym* after = XGetKeyboardMapping(x, static_cast<KeyCode>(minKey), maxKey - minKey + 1, &perKey);
    std::vector<KeySym> mappingAfter(after, after + static_cast<size_t>(maxKey - minKey + 1) * perKey);
    XFree(after);
    CHECK(mappingBefore == mappingAfter);  // the keys that were lent are given back as they were

    // more different characters than there are lent keys: the oldest key is lent again
    {
        std::vector<char32_t> many;
        for (int i = 0; i < 12; ++i) many.push_back(char32_t(0x4E00 + i));
        int arrived = 0;
        for (char32_t ch : many) {
            drain(x);
            d->typeCharacter(ch);
            while (waitEvent(x, KeyPress, ev)) {
                if (keysymOf(ev.xkey) == 0x01000000u + static_cast<KeySym>(ch)) {
                    ++arrived;
                    break;
                }
            }
        }
        CHECK(arrived == 12);
        d->releaseAll();
        drain(x);
        KeySym* again = XGetKeyboardMapping(x, static_cast<KeyCode>(minKey), maxKey - minKey + 1, &perKey);
        std::vector<KeySym> mappingEnd(again, again + static_cast<size_t>(maxKey - minKey + 1) * perKey);
        XFree(again);
        CHECK(mappingBefore == mappingEnd);
    }
    d->typeCharacter(U'\n');
    d->typeCharacter(0);  // controls are not typed

#ifdef FD_CHECK_GUARD
    // ---- the mouse of the person at this computer, told from what the remote side moves
    {
        int count = 0;
        XDeviceInfo* list = XListInputDevices(x, &count);
        XID mouse = 0;  // a pointer device that is not XTest's: what the owner's mouse is to the server
        for (int i = 0; i < count; ++i)
            if (list[i].use == IsXExtensionPointer && !std::strstr(list[i].name, "XTEST")) mouse = list[i].id;
        XFreeDeviceList(list);
        XDevice* device = mouse ? XOpenDevice(x, mouse) : nullptr;
        if (!device) {
            std::printf("(no pointer device of its own on this server: the owner's mouse is not checked)\n");
        } else {
            input::RemoteControlScope controlled;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            auto owner = [&](int dx) {
                int along[2] = {dx, 0};
                XTestFakeDeviceMotionEvent(x, device, True, 0, along, 2, 0);
            };
            auto settle = [&](int ms) {
                XSync(x, False);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            };
            // a sensor trembling by one pixel while the remote side moves the pointer far and fast
            bool paused = false;
            for (int i = 0; i < 6; ++i) {
                owner(i % 2 ? -1 : 1);
                XTestFakeMotionEvent(x, -1, 100 + (i % 2) * 500, 100 + (i % 3) * 150, 0);
                settle(400);
                paused = paused || input::ownerMouse().active(steadyMs());
            }
            check(!paused, "a mouse of the owner trembling does not pause the remote side");
            for (int i = 0; i < 5; ++i) {
                owner(8);
                settle(20);
            }
            settle(200);
            check(input::ownerMouse().active(steadyMs()), "the owner moving their mouse has it to themselves");
            XCloseDevice(x, device);
        }
    }
#endif

    XDestroyWindow(x, win);
    XCloseDisplay(x);
    d.reset();
    std::printf("%d checks, %d failure%s\n", gChecks, gFailures, gFailures == 1 ? "" : "s");
    return gFailures ? 1 : 0;
}
