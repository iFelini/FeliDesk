// A small tool for checking by hand what happens on an X screen, used by the scripts that try the
// program with two virtual screens.
//
//   DISPLAY=:77 felidesk_xprobe paint RRGGBB [seconds]    a window of that colour fills the screen
//   DISPLAY=:77 felidesk_xprobe pixel X Y                 prints the colour of a pixel as "R G B"
//   DISPLAY=:77 felidesk_xprobe pointer                   prints where the pointer is
//   DISPLAY=:77 felidesk_xprobe move X Y | click | key EVDEV | text HEX
//   DISPLAY=:77 felidesk_xprobe listen [seconds]          prints the buttons and keys that arrive in a window
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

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
        a.event_mask = ButtonPressMask | KeyPressMask | PointerMotionMask;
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
                if (e.type == KeyPress) {
                    char buf[8];
                    KeySym s = NoSymbol;
                    XLookupString(&e.xkey, buf, sizeof buf, &s, nullptr);
                    std::printf("key %lu\n", static_cast<unsigned long>(s));
                }
                if (e.type == MotionNotify) std::printf("motion %d,%d\n", e.xmotion.x_root, e.xmotion.y_root);
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        XCloseDisplay(x);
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
    if (mode == "pointer") {
        x11::CursorImage c;
        if (!d->cursor(c)) return 1;
        std::printf("%d %d\n", c.x, c.y);
        return 0;
    }
    if (mode == "move" && argc >= 4) {
        d->movePointer(std::atoi(argv[2]), std::atoi(argv[3]));
        return 0;
    }
    if (mode == "click") {
        d->button(0, true);
        d->button(0, false);
        return 0;
    }
    if (mode == "key" && argc >= 3) {
        d->key(std::atoi(argv[2]), true);
        d->key(std::atoi(argv[2]), false);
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
