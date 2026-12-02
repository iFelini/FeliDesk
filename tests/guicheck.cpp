// A hand for the tests of the window of the program (Linux): it looks at the X server like a person would
// and acts on it like a person would, so a script can drive FeliDesk and look at what it shows.
//
//   guicheck wait TITLE [SECONDS]      waits for a window with this title; prints "ID WxH+X+Y"
//   guicheck shot FILE.png [TITLE]     picture of the screen (or of the window with that title)
//   guicheck click X Y                 moves the pointer (screen pixels) and clicks
//   guicheck move X Y
//   guicheck type TEXT                 types letters, digits and spaces
//   guicheck key NAME                  one key by its X name (Return, Tab, Escape ...)
//   guicheck pixel X Y                 prints "R G B" of a pixel of the screen
//   guicheck colors [TITLE]            prints the number of different colours of the window (a drawn window has many)
//   guicheck count TITLE R G B TOL     how many pixels of the window are that colour (each channel within TOL)
//   guicheck drop TITLE FILE...        drags files onto the window, as a file manager does (XDND); an
//                                      argument "uri:..." is offered as it is. Prints "taken" or "refused"
//   guicheck windows                   lists the windows of the screen: "ID WxH+X+Y TITLE"
#include <cairo.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

namespace {

::Display* gDisplay = nullptr;

std::string titleOf(::Window w) {
    char* name = nullptr;
    if (XFetchName(gDisplay, w, &name) && name) {
        std::string s = name;
        XFree(name);
        return s;
    }
    return {};
}

void walk(::Window w, std::vector<::Window>& out) {
    ::Window root, parent, *kids = nullptr;
    unsigned n = 0;
    if (!XQueryTree(gDisplay, w, &root, &parent, &kids, &n)) return;
    for (unsigned i = 0; i < n; ++i) {
        out.push_back(kids[i]);
        walk(kids[i], out);
    }
    if (kids) XFree(kids);
}

struct Geometry {
    int x = 0, y = 0;
    unsigned w = 0, h = 0;
};

Geometry geometryOf(::Window w) {
    ::Window root, child;
    int x, y;
    unsigned width, height, border, depth;
    XGetGeometry(gDisplay, w, &root, &x, &y, &width, &height, &border, &depth);
    int rx = 0, ry = 0;
    XTranslateCoordinates(gDisplay, w, DefaultRootWindow(gDisplay), 0, 0, &rx, &ry, &child);
    return {rx, ry, width, height};
}

::Window find(const std::string& title, bool onlyViewable = true) {
    std::vector<::Window> all;
    walk(DefaultRootWindow(gDisplay), all);
    for (::Window w : all) {
        if (titleOf(w) != title) continue;
        XWindowAttributes a;
        if (onlyViewable && (!XGetWindowAttributes(gDisplay, w, &a) || a.map_state != IsViewable)) continue;
        return w;
    }
    return 0;
}

// The picture of a window (or of the screen) as it is seen now
cairo_surface_t* grab(::Window w) {
    const Geometry g = geometryOf(w);
    XImage* img = XGetImage(gDisplay, w, 0, 0, g.w, g.h, AllPlanes, ZPixmap);
    if (!img) return nullptr;
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, static_cast<int>(g.w), static_cast<int>(g.h));
    unsigned char* dst = cairo_image_surface_get_data(s);
    const int stride = cairo_image_surface_get_stride(s);
    for (unsigned y = 0; y < g.h; ++y)
        for (unsigned x = 0; x < g.w; ++x) {
            const unsigned long p = XGetPixel(img, static_cast<int>(x), static_cast<int>(y));
            reinterpret_cast<uint32_t*>(dst + y * stride)[x] = static_cast<uint32_t>(p) | 0xFF000000u;
        }
    cairo_surface_mark_dirty(s);
    XDestroyImage(img);
    return s;
}

void click(int x, int y) {
    XTestFakeMotionEvent(gDisplay, -1, x, y, 0);
    XFlush(gDisplay);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    XTestFakeButtonEvent(gDisplay, 1, True, 0);
    XFlush(gDisplay);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    XTestFakeButtonEvent(gDisplay, 1, False, 0);
    XFlush(gDisplay);
}

void tap(KeySym sym, bool shift = false) {
    const KeyCode code = XKeysymToKeycode(gDisplay, sym);
    if (!code) return;
    const KeyCode shiftCode = XKeysymToKeycode(gDisplay, XK_Shift_L);
    if (shift) XTestFakeKeyEvent(gDisplay, shiftCode, True, 0);
    XTestFakeKeyEvent(gDisplay, code, True, 0);
    XFlush(gDisplay);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    XTestFakeKeyEvent(gDisplay, code, False, 0);
    if (shift) XTestFakeKeyEvent(gDisplay, shiftCode, False, 0);
    XFlush(gDisplay);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
}


// The address of a file as a file manager writes it
std::string uriOf(const std::string& path) {
    std::string out = "file://";
    for (const unsigned char c : path) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '.' ||
                           c == '-' || c == '_';
        if (plain) {
            out += static_cast<char>(c);
        } else {
            char code[4];
            std::snprintf(code, sizeof code, "%%%02X", c);
            out += code;
        }
    }
    return out;
}

// The source side of XDND: enters the window, moves over it, drops, and hands over the list when asked
int drop(::Window target, const std::vector<std::string>& items) {
    auto atom = [](const char* name) { return XInternAtom(gDisplay, name, False); };
    Atom type;
    int format;
    unsigned long count = 0, left = 0;
    unsigned char* bytes = nullptr;
    if (XGetWindowProperty(gDisplay, target, atom("XdndAware"), 0, 1, False, AnyPropertyType, &type, &format, &count, &left, &bytes) != Success ||
        !count) {
        std::puts("refused (the window takes no drops)");
        return 1;
    }
    XFree(bytes);
    std::string list;
    for (const auto& item : items) list += (item.rfind("uri:", 0) == 0 ? item.substr(4) : uriOf(item)) + "\r\n";
    const ::Window me = XCreateSimpleWindow(gDisplay, DefaultRootWindow(gDisplay), 0, 0, 1, 1, 0, 0, 0);
    const Atom selection = atom("XdndSelection"), uris = atom("text/uri-list");
    XSetSelectionOwner(gDisplay, selection, me, CurrentTime);
    auto send = [&](const char* what, long one, long two, long three, long four) {
        XEvent m{};
        m.xclient.type = ClientMessage;
        m.xclient.window = target;
        m.xclient.message_type = atom(what);
        m.xclient.format = 32;
        m.xclient.data.l[0] = static_cast<long>(me);
        m.xclient.data.l[1] = one;
        m.xclient.data.l[2] = two;
        m.xclient.data.l[3] = three;
        m.xclient.data.l[4] = four;
        XSendEvent(gDisplay, target, False, NoEventMask, &m);
        XFlush(gDisplay);
    };
    const Geometry g = geometryOf(target);
    send("XdndEnter", 5L << 24, static_cast<long>(uris), 0, 0);
    send("XdndPosition", 0, (static_cast<long>(g.x + static_cast<int>(g.w) / 2) << 16) | (g.y + 40), CurrentTime,
         static_cast<long>(atom("XdndActionCopy")));
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < end) {
        if (!XPending(gDisplay)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        XEvent e;
        XNextEvent(gDisplay, &e);
        if (e.type == ClientMessage && e.xclient.message_type == atom("XdndStatus")) {
            if (!(e.xclient.data.l[1] & 1)) {
                send("XdndLeave", 0, 0, 0, 0);
                std::puts("refused");
                return 1;
            }
            send("XdndDrop", 0, CurrentTime, 0, 0);
        } else if (e.type == SelectionRequest) {
            const XSelectionRequestEvent& r = e.xselectionrequest;
            XEvent n{};
            n.xselection.type = SelectionNotify;
            n.xselection.requestor = r.requestor;
            n.xselection.selection = r.selection;
            n.xselection.target = r.target;
            n.xselection.time = r.time;
            n.xselection.property = None;
            if (r.selection == selection && r.target == uris) {
                XChangeProperty(gDisplay, r.requestor, r.property, uris, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(list.data()), static_cast<int>(list.size()));
                n.xselection.property = r.property;
            }
            XSendEvent(gDisplay, r.requestor, False, 0, &n);
            XFlush(gDisplay);
        } else if (e.type == ClientMessage && e.xclient.message_type == atom("XdndFinished")) {
            const bool taken = (e.xclient.data.l[1] & 1) != 0;
            std::puts(taken ? "taken" : "refused (nothing usable)");
            return taken ? 0 : 1;
        }
    }
    std::puts("no answer");
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fputs("uso: guicheck wait|shot|click|move|type|key|pixel|colors|windows ...\n", stderr);
        return 2;
    }
    gDisplay = XOpenDisplay(nullptr);
    if (!gDisplay) {
        std::fputs("nessuno schermo X (DISPLAY)\n", stderr);
        return 2;
    }
    const std::string cmd = argv[1];
    if (cmd == "wait" && argc >= 3) {
        const int seconds = argc >= 4 ? std::atoi(argv[3]) : 10;
        for (int i = 0; i < seconds * 10; ++i) {
            if (::Window w = find(argv[2])) {
                const Geometry g = geometryOf(w);
                std::printf("%lu %ux%u+%d+%d\n", w, g.w, g.h, g.x, g.y);
                return 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[2]);
        return 1;
    }
    if (cmd == "drop" && argc >= 4) {
        const ::Window w = find(argv[2]);
        if (!w) {
            std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[2]);
            return 1;
        }
        return drop(w, std::vector<std::string>(argv + 3, argv + argc));
    }
    if (cmd == "windows") {
        std::vector<::Window> all;
        walk(DefaultRootWindow(gDisplay), all);
        for (::Window w : all) {
            XWindowAttributes a;
            if (!XGetWindowAttributes(gDisplay, w, &a) || a.map_state != IsViewable) continue;
            const std::string t = titleOf(w);
            if (t.empty()) continue;
            const Geometry g = geometryOf(w);
            std::printf("%lu %ux%u+%d+%d %s\n", w, g.w, g.h, g.x, g.y, t.c_str());
        }
        return 0;
    }
    if (cmd == "shot" && argc >= 3) {
        ::Window w = DefaultRootWindow(gDisplay);
        if (argc >= 4) {
            w = find(argv[3]);
            if (!w) {
                std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[3]);
                return 1;
            }
        }
        cairo_surface_t* s = grab(w);
        if (!s) return 1;
        const bool ok = cairo_surface_write_to_png(s, argv[2]) == CAIRO_STATUS_SUCCESS;
        cairo_surface_destroy(s);
        return ok ? 0 : 1;
    }
    if (cmd == "colors") {
        ::Window w = DefaultRootWindow(gDisplay);
        if (argc >= 3) {
            w = find(argv[2]);
            if (!w) return 1;
        }
        cairo_surface_t* s = grab(w);
        if (!s) return 1;
        std::set<uint32_t> seen;
        const unsigned char* d = cairo_image_surface_get_data(s);
        const int stride = cairo_image_surface_get_stride(s);
        for (int y = 0; y < cairo_image_surface_get_height(s); ++y)
            for (int x = 0; x < cairo_image_surface_get_width(s); ++x) {
                seen.insert(reinterpret_cast<const uint32_t*>(d + y * stride)[x]);
                if (seen.size() > 100000) break;
            }
        std::printf("%zu\n", seen.size());
        cairo_surface_destroy(s);
        return 0;
    }
    if (cmd == "count" && argc >= 7) {
        // every window with this title (there are two pointer marks, say)
        std::vector<::Window> all, wanted;
        walk(DefaultRootWindow(gDisplay), all);
        for (::Window w : all) {
            XWindowAttributes a;
            if (titleOf(w) == argv[2] && XGetWindowAttributes(gDisplay, w, &a) && a.map_state == IsViewable) wanted.push_back(w);
        }
        if (wanted.empty()) return 1;
        const int want[3] = {std::atoi(argv[3]), std::atoi(argv[4]), std::atoi(argv[5])};
        const int tol = std::atoi(argv[6]);
        long n = 0;
        for (const ::Window w : wanted) {
            cairo_surface_t* s = grab(w);
            if (!s) continue;
            const unsigned char* d = cairo_image_surface_get_data(s);
            const int stride = cairo_image_surface_get_stride(s);
            for (int y = 0; y < cairo_image_surface_get_height(s); ++y)
                for (int x = 0; x < cairo_image_surface_get_width(s); ++x) {
                    const uint32_t p = reinterpret_cast<const uint32_t*>(d + y * stride)[x];
                    const int c[3] = {static_cast<int>((p >> 16) & 255), static_cast<int>((p >> 8) & 255), static_cast<int>(p & 255)};
                    if (std::abs(c[0] - want[0]) <= tol && std::abs(c[1] - want[1]) <= tol && std::abs(c[2] - want[2]) <= tol) ++n;
                }
            cairo_surface_destroy(s);
        }
        std::printf("%ld\n", n);
        return 0;
    }
    if (cmd == "pixel" && argc >= 4) {
        XImage* img = XGetImage(gDisplay, DefaultRootWindow(gDisplay), std::atoi(argv[2]), std::atoi(argv[3]), 1, 1, AllPlanes, ZPixmap);
        if (!img) return 1;
        const unsigned long p = XGetPixel(img, 0, 0);
        std::printf("%lu %lu %lu\n", (p >> 16) & 255, (p >> 8) & 255, p & 255);
        XDestroyImage(img);
        return 0;
    }
    if (cmd == "click" && argc >= 4) {
        click(std::atoi(argv[2]), std::atoi(argv[3]));
        return 0;
    }
    if (cmd == "move" && argc >= 4) {
        XTestFakeMotionEvent(gDisplay, -1, std::atoi(argv[2]), std::atoi(argv[3]), 0);
        XFlush(gDisplay);
        return 0;
    }
    if (cmd == "type" && argc >= 3) {
        for (const char* p = argv[2]; *p; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            const bool upper = c >= 'A' && c <= 'Z';
            tap(c == ' ' ? XK_space : static_cast<KeySym>(upper ? c + 32 : c), upper);
        }
        return 0;
    }
    if (cmd == "key" && argc >= 3) {
        const KeySym sym = XStringToKeysym(argv[2]);
        if (sym == NoSymbol) return 2;
        tap(sym);
        return 0;
    }
    std::fputs("comando sconosciuto\n", stderr);
    return 2;
}
