// A hand for the tests of the window of the program (Linux): it looks at the X server like a person would
// and acts on it like a person would, so a script can drive FeliDesk and look at what it shows.
//
//   guicheck wait TITLE [SECONDS]      waits for a window with this title; prints "ID WxH+X+Y"
//   guicheck shot FILE.png [TITLE]     picture of the screen (or of the window with that title)
//   guicheck click X Y                 moves the pointer (screen pixels) and clicks
//   guicheck move X Y
//   guicheck own-click X Y             a click with a mouse of this screen that is not that of XTest: during a
//                                      session FeliDesk takes it for the person's own
//   guicheck moves X1 Y1 X2 Y2         two movements right after each other
//   guicheck down|up N                 a button of the mouse pressed or released
//   guicheck hold|let-go NAME          a key held down, and released
//   guicheck chord CODE...             keys by their place (evdev codes: KEY_Q is 16): pressed in this order,
//                                      released in the opposite one
//   guicheck lost-press TITLE X Y [N]  the window is told of a press whose release never comes
//   guicheck lost-key TITLE NAME       the same for a key
//   guicheck type TEXT                types letters, digits and spaces
//   guicheck key NAME                  one key by its X name (Return, Tab, Escape ...)
//   guicheck pixel X Y                 prints "R G B" of a pixel of the screen
//   guicheck colors [TITLE]            prints the number of different colours of the window (a drawn window has many)
//   guicheck count TITLE R G B TOL     how many pixels of the window are that colour (each channel within TOL)
//   guicheck drop TITLE FILE...        drags files onto the window, as a file manager does (XDND); an
//                                      argument "uri:..." is offered as it is. Prints "taken" or "refused"
//   guicheck wm SECONDS                plays a window manager like those of the desktops for that long: it
//                                      puts every window in a frame, shows it a moment later, obeys the size
//                                      limits a window declares and gives it the focus. Without it an X server
//                                      of the tests shows windows at once, which no desktop does.
//   guicheck compositor SECONDS        says for that long that a program composes the screen (_NET_WM_CM_S0),
//                                      as on the desktops that show what is transparent in a window
//   guicheck corners TITLE [FILE.png]  the window as a compositor that ignores the shape extension (that of
//                                      niri) would show it: "depth N corners A A A A top A centre A", how
//                                      opaque the picture is there; with FILE its picture over magenta
//   guicheck windows                   lists the windows of the screen: "ID WxH+X+Y TITLE"
//   guicheck floats TITLE              what the window tells the desktop of its size, and whether niri would
//                                      float it: "min WxH max WxH type NAME [transient] -> floating|tiled"
#include <cairo.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput.h>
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

bool gOtherManager = false;
int managerErrors(::Display*, XErrorEvent* e) {
    if (e->error_code == BadAccess) gOtherManager = true;
    return 0;
}

int manage(int seconds) {
    XSetErrorHandler(managerErrors);
    const ::Window root = DefaultRootWindow(gDisplay);
    XSelectInput(gDisplay, root, SubstructureRedirectMask | SubstructureNotifyMask);
    XSync(gDisplay, False);
    if (gOtherManager) {
        std::fputs("another window manager is running\n", stderr);
        return 1;
    }
    const Atom activate = XInternAtom(gDisplay, "_NET_ACTIVE_WINDOW", False);
    struct Client {
        ::Window frame = 0;
        int stage = 0;  // 0 asked to be shown, 1 in its frame (not visible yet), 2 visible
        std::chrono::steady_clock::time_point when;
    };
    std::map<::Window, Client> clients;
    auto limit = [&](::Window w, int& width, int& height) {
        XSizeHints hints{};
        long supplied = 0;
        if (!XGetWMNormalHints(gDisplay, w, &hints, &supplied)) return;
        if (hints.flags & PMaxSize) width = std::min(width, hints.max_width), height = std::min(height, hints.max_height);
        if (hints.flags & PMinSize) width = std::max(width, hints.min_width), height = std::max(height, hints.min_height);
    };
    auto focus = [&](::Window w) {
        XWMHints* hints = XGetWMHints(gDisplay, w);
        const bool wanted = !hints || !(hints->flags & InputHint) || hints->input;
        if (hints) XFree(hints);
        if (wanted) XSetInputFocus(gDisplay, w, RevertToPointerRoot, CurrentTime);
    };
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    std::puts("window manager ready");
    std::fflush(stdout);
    while (std::chrono::steady_clock::now() < end) {
        const auto now = std::chrono::steady_clock::now();
        for (auto& [w, c] : clients) {
            if (c.stage == 2 || now < c.when) continue;
            if (c.stage == 0) {
                const Geometry g = geometryOf(w);
                XSetWindowAttributes a{};
                a.override_redirect = True;
                c.frame = XCreateWindow(gDisplay, root, g.x, g.y, std::max(1u, g.w), std::max(1u, g.h), 0, CopyFromParent, InputOutput,
                                        CopyFromParent, CWOverrideRedirect, &a);
                XSelectInput(gDisplay, c.frame, SubstructureRedirectMask | SubstructureNotifyMask);
                XReparentWindow(gDisplay, w, c.frame, 0, 0);
                XMapWindow(gDisplay, w);  // mapped, but not visible until its frame is
                c.stage = 1;
                c.when = now + std::chrono::milliseconds(120);
            } else {
                XMapRaised(gDisplay, c.frame);
                focus(w);
                c.stage = 2;
            }
            XFlush(gDisplay);
        }
        if (!XPending(gDisplay)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        XEvent e;
        XNextEvent(gDisplay, &e);
        if (e.type == MapRequest) {
            const ::Window w = e.xmaprequest.window;
            auto it = clients.find(w);
            if (it == clients.end()) clients[w] = {0, 0, now + std::chrono::milliseconds(150)};
        } else if (e.type == ConfigureRequest) {
            const XConfigureRequestEvent& r = e.xconfigurerequest;
            XWindowChanges change{r.x, r.y, r.width, r.height, r.border_width, r.above, r.detail};
            const Geometry g = geometryOf(r.window);
            int width = (r.value_mask & CWWidth) ? r.width : static_cast<int>(g.w);
            int height = (r.value_mask & CWHeight) ? r.height : static_cast<int>(g.h);
            limit(r.window, width, height);
            change.width = width;
            change.height = height;
            auto it = clients.find(r.window);
            if (it != clients.end() && it->second.frame) {
                if (r.value_mask & (CWX | CWY))
                    XMoveWindow(gDisplay, it->second.frame, (r.value_mask & CWX) ? r.x : g.x, (r.value_mask & CWY) ? r.y : g.y);
                XResizeWindow(gDisplay, it->second.frame, static_cast<unsigned>(std::max(1, width)), static_cast<unsigned>(std::max(1, height)));
                XResizeWindow(gDisplay, r.window, static_cast<unsigned>(std::max(1, width)), static_cast<unsigned>(std::max(1, height)));
                if (r.value_mask & CWStackMode) XRaiseWindow(gDisplay, it->second.frame);
            } else {
                XConfigureWindow(gDisplay, r.window, static_cast<unsigned>(r.value_mask), &change);
            }
        } else if (e.type == ClientMessage && e.xclient.message_type == activate) {
            auto it = clients.find(e.xclient.window);
            if (it != clients.end() && it->second.stage == 2) {
                XRaiseWindow(gDisplay, it->second.frame);
                focus(it->first);
            }
        } else if ((e.type == UnmapNotify && clients.count(e.xunmap.window) && e.xunmap.event == clients[e.xunmap.window].frame &&
                    clients[e.xunmap.window].stage == 2) ||
                   (e.type == DestroyNotify && clients.count(e.xdestroywindow.window))) {
            const ::Window w = e.type == UnmapNotify ? e.xunmap.window : e.xdestroywindow.window;
            const Client c = clients[w];
            clients.erase(w);
            if (c.frame) {
                if (e.type == UnmapNotify) {  // hidden: given back to the screen, as managers do
                    const Geometry g = geometryOf(c.frame);
                    XReparentWindow(gDisplay, w, root, g.x, g.y);
                }
                XDestroyWindow(gDisplay, c.frame);
            }
        }
        XFlush(gDisplay);
    }
    return 0;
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
    if (cmd == "wm" && argc >= 3) return manage(std::atoi(argv[2]));
    if (cmd == "floats" && argc >= 3) {
        const ::Window w = find(argv[2]);
        if (!w) {
            std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[2]);
            return 1;
        }
        XSizeHints hints{};
        long supplied = 0;
        if (!XGetWMNormalHints(gDisplay, w, &hints, &supplied)) hints.flags = 0;
        const int minW = hints.flags & PMinSize ? hints.min_width : 0, minH = hints.flags & PMinSize ? hints.min_height : 0;
        const int maxW = hints.flags & PMaxSize ? hints.max_width : 0, maxH = hints.flags & PMaxSize ? hints.max_height : 0;
        std::string type = "none";
        Atom actual;
        int format = 0;
        unsigned long count = 0, left = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(gDisplay, w, XInternAtom(gDisplay, "_NET_WM_WINDOW_TYPE", False), 0, 1, False, AnyPropertyType, &actual,
                               &format, &count, &left, &data) == Success &&
            data && count) {
            char* name = XGetAtomName(gDisplay, *reinterpret_cast<Atom*>(data));
            if (name) type = name;
            if (name) XFree(name);
        }
        if (data) XFree(data);
        ::Window parent = 0;
        const bool transient = XGetTransientForHint(gDisplay, w, &parent) != 0;
        const Geometry g = geometryOf(w);
        // niri floats a window with a parent, or whose height cannot change (xwayland-satellite passes the
        // limits on as they are); what is declared must also be the size the window has
        const bool floating = transient || (minH > 0 && minH == maxH);
        std::printf("size %ux%u min %dx%d max %dx%d type %s%s -> %s\n", g.w, g.h, minW, minH, maxW, maxH, type.c_str(),
                    transient ? " transient" : "", floating ? "floating" : "tiled");
        return 0;
    }
    if (cmd == "compositor" && argc >= 3) {
        const ::Window me = XCreateSimpleWindow(gDisplay, DefaultRootWindow(gDisplay), 0, 0, 1, 1, 0, 0, 0);
        XSetSelectionOwner(gDisplay, XInternAtom(gDisplay, "_NET_WM_CM_S0", False), me, CurrentTime);
        XSync(gDisplay, False);
        std::this_thread::sleep_for(std::chrono::seconds(std::atoi(argv[2])));
        return 0;
    }
    if (cmd == "corners" && argc >= 3) {
        const ::Window w = find(argv[2]);
        XWindowAttributes a{};
        if (!w || !XGetWindowAttributes(gDisplay, w, &a)) {
            std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[2]);
            return 1;
        }
        XImage* img = XGetImage(gDisplay, w, 0, 0, static_cast<unsigned>(a.width), static_cast<unsigned>(a.height), AllPlanes, ZPixmap);
        if (!img) return 1;
        // without a picture of its own opacity (depth 24) a window is opaque all over
        auto opacity = [&](int x, int y) { return a.depth == 32 ? static_cast<int>(XGetPixel(img, x, y) >> 24) : 255; };
        std::printf("depth %d corners %d %d %d %d top %d centre %d\n", a.depth, opacity(1, 1), opacity(a.width - 2, 1),
                    opacity(1, a.height - 2), opacity(a.width - 2, a.height - 2), opacity(a.width / 2, 1), opacity(a.width / 2, a.height / 2));
        if (argc >= 4) {
            cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, a.width, a.height);
            unsigned char* dst = cairo_image_surface_get_data(s);
            const int stride = cairo_image_surface_get_stride(s);
            for (int y = 0; y < a.height; ++y)
                for (int x = 0; x < a.width; ++x) {
                    const auto p = static_cast<uint32_t>(XGetPixel(img, x, y));
                    const uint32_t rest = 255u - static_cast<uint32_t>(opacity(x, y));
                    // the colours of a window with opacity are already multiplied by it
                    const uint32_t r = std::min(255u, ((p >> 16) & 0xFF) + rest), g = (p >> 8) & 0xFF,
                                   b = std::min(255u, (p & 0xFF) + rest);
                    reinterpret_cast<uint32_t*>(dst + y * stride)[x] = 0xFF000000u | r << 16 | g << 8 | b;
                }
            cairo_surface_mark_dirty(s);
            cairo_surface_write_to_png(s, argv[3]);
            cairo_surface_destroy(s);
        }
        XDestroyImage(img);
        return 0;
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
    if (cmd == "own-click" && argc >= 4) {
        int count = 0;
        XDeviceInfo* list = XListInputDevices(gDisplay, &count);
        XID mouse = 0;
        for (int i = 0; i < count; ++i)
            if (list[i].use == IsXExtensionPointer && !std::strstr(list[i].name, "XTEST")) mouse = list[i].id;
        XFreeDeviceList(list);
        XDevice* device = mouse ? XOpenDevice(gDisplay, mouse) : nullptr;
        if (!device) {
            std::fputs("nessun mouse oltre a quello di XTest\n", stderr);
            return 1;
        }
        XTestFakeMotionEvent(gDisplay, -1, std::atoi(argv[2]), std::atoi(argv[3]), 0);
        XSync(gDisplay, False);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        XTestFakeDeviceButtonEvent(gDisplay, device, 1, True, nullptr, 0, 0);
        XSync(gDisplay, False);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        XTestFakeDeviceButtonEvent(gDisplay, device, 1, False, nullptr, 0, 0);
        XSync(gDisplay, False);
        XCloseDevice(gDisplay, device);
        return 0;
    }
    if (cmd == "move" && argc >= 4) {
        XTestFakeMotionEvent(gDisplay, -1, std::atoi(argv[2]), std::atoi(argv[3]), 0);
        XFlush(gDisplay);
        return 0;
    }
    if (cmd == "moves" && argc >= 6) {
        // two movements one right after the other, as of a mouse that stops short
        XTestFakeMotionEvent(gDisplay, -1, std::atoi(argv[2]), std::atoi(argv[3]), 0);
        XFlush(gDisplay);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        XTestFakeMotionEvent(gDisplay, -1, std::atoi(argv[4]), std::atoi(argv[5]), 0);
        XFlush(gDisplay);
        return 0;
    }
    if ((cmd == "hold" || cmd == "let-go") && argc >= 3) {
        const KeySym sym = XStringToKeysym(argv[2]);
        if (sym == NoSymbol) return 2;
        XTestFakeKeyEvent(gDisplay, XKeysymToKeycode(gDisplay, sym), cmd == "hold" ? True : False, 0);
        XFlush(gDisplay);
        return 0;
    }
    if (cmd == "chord" && argc >= 3) {
        // by place, whatever the layout of this screen writes there
        for (int i = 2; i < argc; ++i) XTestFakeKeyEvent(gDisplay, static_cast<unsigned>(std::atoi(argv[i]) + 8), True, 0);
        XFlush(gDisplay);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        for (int i = argc - 1; i >= 2; --i) XTestFakeKeyEvent(gDisplay, static_cast<unsigned>(std::atoi(argv[i]) + 8), False, 0);
        XFlush(gDisplay);
        return 0;
    }
    if ((cmd == "down" || cmd == "up") && argc >= 3) {
        XTestFakeButtonEvent(gDisplay, static_cast<unsigned>(std::atoi(argv[2])), cmd == "down" ? True : False, 0);
        XFlush(gDisplay);
        return 0;
    }
    if ((cmd == "lost-press" && argc >= 5) || (cmd == "lost-key" && argc >= 4)) {
        // A press whose release never comes, as when the desktop takes the mouse or the keyboard away while
        // it is held: the window is told of the press, while the devices of this screen hold nothing.
        const ::Window w = find(argv[2]);
        if (!w) {
            std::fprintf(stderr, "nessuna finestra \"%s\"\n", argv[2]);
            return 1;
        }
        const Geometry g = geometryOf(w);
        XEvent e{};
        if (cmd == "lost-press") {
            const int x = std::atoi(argv[3]), y = std::atoi(argv[4]);
            XTestFakeMotionEvent(gDisplay, -1, x, y, 0);
            XSync(gDisplay, False);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            e.xbutton.type = ButtonPress;
            e.xbutton.window = w;
            e.xbutton.root = DefaultRootWindow(gDisplay);
            e.xbutton.x = x - g.x;
            e.xbutton.y = y - g.y;
            e.xbutton.x_root = x;
            e.xbutton.y_root = y;
            e.xbutton.button = argc >= 6 ? static_cast<unsigned>(std::atoi(argv[5])) : 1;
            e.xbutton.same_screen = True;
            XSendEvent(gDisplay, w, True, ButtonPressMask, &e);
        } else {
            const KeySym sym = XStringToKeysym(argv[3]);
            if (sym == NoSymbol) return 2;
            e.xkey.type = KeyPress;
            e.xkey.window = w;
            e.xkey.root = DefaultRootWindow(gDisplay);
            e.xkey.keycode = XKeysymToKeycode(gDisplay, sym);
            e.xkey.same_screen = True;
            XSendEvent(gDisplay, w, True, KeyPressMask, &e);
        }
        XSync(gDisplay, False);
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
        // "ctrl+alt+End" holds the two while the key is pressed
        std::string name = argv[2];
        const bool chord = name.rfind("ctrl+alt+", 0) == 0;
        if (chord) name = name.substr(9);
        const KeySym sym = XStringToKeysym(name.c_str());
        if (sym == NoSymbol) return 2;
        const KeyCode ctrl = XKeysymToKeycode(gDisplay, XK_Control_L), alt = XKeysymToKeycode(gDisplay, XK_Alt_L);
        if (chord) {
            XTestFakeKeyEvent(gDisplay, ctrl, True, 0);
            XTestFakeKeyEvent(gDisplay, alt, True, 0);
        }
        tap(sym);
        if (chord) {
            XTestFakeKeyEvent(gDisplay, alt, False, 0);
            XTestFakeKeyEvent(gDisplay, ctrl, False, 0);
            XFlush(gDisplay);
        }
        return 0;
    }
    std::fputs("comando sconosciuto\n", stderr);
    return 2;
}
