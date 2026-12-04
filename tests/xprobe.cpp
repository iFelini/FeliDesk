// A small tool for checking by hand what happens on an X screen, used by the scripts that try the
// program with two virtual screens.
//
//   DISPLAY=:77 felidesk_xprobe paint RRGGBB [seconds]    a window of that colour fills the screen
//   DISPLAY=:77 felidesk_xprobe pixel X Y                 prints the colour of a pixel as "R G B"
//   DISPLAY=:77 felidesk_xprobe size                      prints the size of the first screen as it is taken
//   DISPLAY=:77 felidesk_xprobe pointer                   prints where the pointer is
//   DISPLAY=:77 felidesk_xprobe move X Y | click | tap X Y | key EVDEV | text HEX | held MODIFIER KEY
//   DISPLAY=:77 felidesk_xprobe meaning VK [HEX...]        Ctrl and the key that arrives as VK, then characters,
//                                                         as the other computer sends them
//   DISPLAY=:77 felidesk_xprobe listen [seconds]          prints the buttons and keys that arrive in a window
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "input/injector.h"
#include "video/cpu_image.h"
#include "x11/x11_display.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>

using namespace fd;

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string mode = argv[1];
    if (mode == "paint" || mode == "listen") {
        ::Display* x = XOpenDisplay(nullptr);
        if (!x) return 1;
        const unsigned long colour = mode == "paint" && argc > 2 ? std::strtoul(argv[2], nullptr, 16) : 0x808080;
        XSetWindowAttributes a{};
        a.override_redirect = True;
        a.background_pixel = colour;
        a.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask | PointerMotionMask;
        Window w = XCreateWindow(x, DefaultRootWindow(x), 0, 0, static_cast<unsigned>(DisplayWidth(x, 0)), static_cast<unsigned>(DisplayHeight(x, 0)), 0,
                                 CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &a);
        XMapRaised(x, w);
        XSetInputFocus(x, w, RevertToParent, CurrentTime);
        XSync(x, False);
        const int seconds = argc > (mode == "paint" ? 3 : 2) ? std::atoi(argv[mode == "paint" ? 3 : 2]) : 30;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < end) {
            while (XPending(x)) {
                XEvent e;
                XNextEvent(x, &e); if (e.type == MappingNotify) XRefreshKeyboardMapping(&e.xmapping);
                if (e.type == ButtonPress) {
                    std::printf("button %u at %d,%d\n", e.xbutton.button, e.xbutton.x, e.xbutton.y);
                    XSetInputFocus(x, w, RevertToParent, CurrentTime);  // a clicked window gets the keys, as on a desktop
                }
                if (e.type == ButtonRelease) std::printf("release %u at %d,%d\n", e.xbutton.button, e.xbutton.x, e.xbutton.y);
                if (e.type == KeyPress || e.type == KeyRelease) {
                    char buf[8];
                    KeySym s = NoSymbol;
                    XLookupString(&e.xkey, buf, sizeof buf, &s, nullptr);
                    std::printf("%s %lu\n", e.type == KeyPress ? "key" : "keyup", static_cast<unsigned long>(s));
                }
                // with what is held, as the server sees it: "held" while any button is
                if (e.type == MotionNotify)
                    std::printf("motion %d,%d%s\n", e.xmotion.x_root, e.xmotion.y_root,
                                e.xmotion.state & (Button1Mask | Button2Mask | Button3Mask) ? " held" : "");
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        XCloseDisplay(x);
        return 0;
    }
    if (mode == "meaning" && argc >= 3) {
        input::InputInjector injector;
        auto send = [&](InputType type, uint8_t flags, uint16_t scan, uint16_t vk, int data = 0) {
            InputEvent e{};
            e.type = static_cast<uint8_t>(type);
            e.flags = flags;
            e.scan = scan;
            e.vk = vk;
            e.data = static_cast<int16_t>(data);
            injector.apply(e);
        };
        const auto pause = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
        send(InputType::ReleaseAll, 0, 0, 0);
        pause(800);  // the desktop has told its programs of the keyboard that appeared
        const auto vk = static_cast<uint16_t>(std::strtoul(argv[2], nullptr, 16));
        send(InputType::Key, kInputDown, 0x1D, 0);
        send(InputType::Key, kInputDown, 0, vk);
        send(InputType::Key, 0, 0, vk);
        send(InputType::Key, 0, 0x1D, 0);
        for (int i = 3; i < argc; ++i) {
            pause(100);
            send(InputType::Text, kInputDown, 0, 0, static_cast<int>(std::strtoul(argv[i], nullptr, 16)));
        }
        pause(700);
        return 0;
    }
    auto d = x11::Display::open();
    if (!d) return 1;
    if (mode == "pixel" && argc >= 4) {
        const auto monitors = d->monitors();
        video::Image shot;
        if (!d->capture(monitors[0], shot)) return 1;
        const int px = std::atoi(argv[2]), py = std::atoi(argv[3]);
        if (px < 0 || py < 0 || px >= shot.width || py >= shot.height) return 1;
        const uint8_t* p = shot.plane[0].data() + static_cast<size_t>(py) * shot.stride[0] + px * 4;
        std::printf("%d %d %d\n", p[2], p[1], p[0]);
        return 0;
    }
    if (mode == "size") {  // of the first screen, as it is taken
        const auto monitors = d->monitors();
        video::Image shot;
        if (!d->capture(monitors[0], shot)) return 1;
        std::printf("%d %d (monitor %d %d)\n", shot.width, shot.height, monitors[0].width, monitors[0].height);
        return 0;
    }
    if (mode == "pointer") {
        x11::CursorImage c;
        if (!d->cursor(c)) return 1;
        std::printf("%d %d\n", c.x, c.y);
        return 0;
    }
    // A compositor drops what it has not read yet from a program that is gone: each action waits a moment
    const auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); };
    if (mode == "move" && argc >= 4) {
        d->movePointer(std::atoi(argv[2]), std::atoi(argv[3]));
        settle();
        return 0;
    }
    // both from one mouse: a seat with no other has none between one program and the next
    if (mode == "tap" && argc >= 4) {
        d->movePointer(std::atoi(argv[2]), std::atoi(argv[3]));
        settle();
        d->button(0, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        d->button(0, false);
        settle();
        return 0;
    }
    if (mode == "click") {
        d->button(0, true);
        d->button(0, false);
        settle();
        return 0;
    }
    if (mode == "key" && argc >= 3) {
        d->key(std::atoi(argv[2]), true);
        d->key(std::atoi(argv[2]), false);
        settle();
        return 0;
    }
    if (mode == "held" && argc >= 4) {
        // a modifier told down three times, as a key held on a Windows keyboard repeats, and released once;
        // then a key, which must arrive without it
        const int modifier = std::atoi(argv[2]);
        for (int i = 0; i < 3; ++i) d->key(modifier, true);
        d->key(modifier, false);
        d->key(std::atoi(argv[3]), true);
        d->key(std::atoi(argv[3]), false);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return 0;
    }
    if (mode == "text" && argc >= 3) {
        d->typeCharacter(static_cast<char32_t>(std::strtoul(argv[2], nullptr, 16)));
        // the lent key is given back when this ends: programs must have time to read what it wrote
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        return 0;
    }
    return 2;
}
