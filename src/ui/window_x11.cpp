// The windows of FeliDesk on Linux (X11): the same Window class as on Windows (ui/window.cpp), with Xlib.
// Events are turned into what the immediate mode interface expects (ui/widgets.h), and each frame is
// drawn by the Cairo canvas (ui/gfx_cairo.cpp) and copied to the window.
#include <fcntl.h>
#include <poll.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "core/log.h"
#include "input/keyboard.h"
#include "input/remote_guard.h"
#include "ui/window.h"
#include "ui/x11_present.h"
#include "x11/x11_display.h"

// Xlib last: its macros (None, Bool, Status ...) must not reach the headers above
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xrender.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>

namespace fd::ui {
namespace {

struct Global {
    ::Display* dpy = nullptr;
    int screen = 0;
    unsigned long root = 0;
    XIM xim = nullptr;
    float scale = 1.0f;
    Atom wmDelete = 0, netWmName = 0, utf8 = 0, wmState = 0, maxV = 0, maxH = 0, above = 0, motif = 0, moveResize = 0,
         windowType = 0, utility = 0, normalType = 0, netActive = 0, skipTaskbar = 0, wmIcon = 0;
    Cursor cursors[7] = {};
    bool stopHeld = false;
    std::function<void()> stopPressed;
    std::map<int, Cursor> made;  // shapes made from pictures, by their number (from 100)
    int nextShape = 100;
    std::map<unsigned long, Window*> windows;
    std::vector<unsigned long> order;
    int wake[2] = {-1, -1};  // a byte written here (from any thread) ends the wait for events
    // a picture in memory shared with the X server, through which frames reach the windows
    XShmSegmentInfo segment{};
    XImage* shared = nullptr;
    bool noShared = false;  // this server does not offer it
    // pictures with opacity, for the rounded windows on a desktop that shows what is transparent
    Visual* alphaVisual = nullptr;
    Colormap alphaMap = 0;
    std::map<unsigned long, int> rounded;  // the windows made so, each with the radius of its corners (pixels)
};

Global& G() {
    static Global g;
    return g;
}

Window* gDrawing = nullptr;  // the window whose frame is being drawn

::Display* openDisplay() {
    Global& g = G();
    if (g.dpy) return g.dpy;
    x11::initThreads();  // before anything else of Xlib, with the handler of errors
    g.dpy = XOpenDisplay(nullptr);
    if (!g.dpy) return nullptr;
    if (::pipe(g.wake) == 0) {
        for (int fd : g.wake) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
    g.screen = DefaultScreen(g.dpy);
    g.root = DefaultRootWindow(g.dpy);
    XVisualInfo found{};
    if (XMatchVisualInfo(g.dpy, g.screen, 32, TrueColor, &found) && found.red_mask == 0xFF0000 && found.green_mask == 0xFF00 &&
        found.blue_mask == 0xFF) {
        g.alphaVisual = found.visual;
        g.alphaMap = XCreateColormap(g.dpy, g.root, found.visual, AllocNone);
    }
    XSetLocaleModifiers("");
    g.xim = XOpenIM(g.dpy, nullptr, nullptr, nullptr);
    auto atom = [&](const char* n) { return XInternAtom(g.dpy, n, False); };
    g.wmDelete = atom("WM_DELETE_WINDOW");
    g.netWmName = atom("_NET_WM_NAME");
    g.utf8 = atom("UTF8_STRING");
    g.wmState = atom("_NET_WM_STATE");
    g.maxV = atom("_NET_WM_STATE_MAXIMIZED_VERT");
    g.maxH = atom("_NET_WM_STATE_MAXIMIZED_HORZ");
    g.above = atom("_NET_WM_STATE_ABOVE");
    g.skipTaskbar = atom("_NET_WM_STATE_SKIP_TASKBAR");
    g.motif = atom("_MOTIF_WM_HINTS");
    g.moveResize = atom("_NET_WM_MOVERESIZE");
    g.windowType = atom("_NET_WM_WINDOW_TYPE");
    g.utility = atom("_NET_WM_WINDOW_TYPE_UTILITY");
    g.normalType = atom("_NET_WM_WINDOW_TYPE_NORMAL");
    g.netActive = atom("_NET_ACTIVE_WINDOW");
    g.wmIcon = atom("_NET_WM_ICON");
    const unsigned shapes[6] = {XC_left_ptr, XC_hand2, XC_xterm, XC_sb_h_double_arrow, XC_sb_v_double_arrow, XC_fleur};
    for (int i = 0; i < 6; ++i) g.cursors[i] = XCreateFontCursor(g.dpy, shapes[i]);
    {
        // a pointer with no picture, for the window that draws the other computer's pointer itself
        char empty[1] = {0};
        Pixmap blank = XCreateBitmapFromData(g.dpy, g.root, empty, 1, 1);
        XColor black{};
        g.cursors[6] = XCreatePixmapCursor(g.dpy, blank, blank, &black, &black, 0, 0);
        XFreePixmap(g.dpy, blank);
    }
    // a held key repeats as presses, without releases in between
    Bool detectable = False;
    XkbSetDetectableAutoRepeat(g.dpy, True, &detectable);
    // the scale of the screen: the user's setting, else the resolution the desktop reports
    float scale = 1.0f;
    if (const char* env = std::getenv("FELIDESK_SCALE")) {
        scale = static_cast<float>(std::atof(env));
    } else if (const char* resources = XResourceManagerString(g.dpy)) {
        const char* at = std::strstr(resources, "Xft.dpi:");
        if (at) scale = static_cast<float>(std::atof(at + 8)) / 96.0f;
    }
    if (scale < 1.0f || scale > 4.0f) scale = 1.0f;
    g.scale = std::round(scale * 4.0f) / 4.0f;
    return g.dpy;
}

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// What the interface knows a key as: the virtual-key code of Windows
unsigned virtualKey(unsigned long sym) {
    if (sym >= XK_a && sym <= XK_z) return static_cast<unsigned>('A' + (sym - XK_a));
    if (sym >= XK_A && sym <= XK_Z) return static_cast<unsigned>(sym);
    if (sym >= XK_0 && sym <= XK_9) return static_cast<unsigned>(sym);
    switch (sym) {
        case XK_BackSpace: return VK_BACK;
        case XK_Tab: case XK_ISO_Left_Tab: return VK_TAB;
        case XK_Return: case XK_KP_Enter: return VK_RETURN;
        case XK_Escape: return VK_ESCAPE;
        case XK_space: return VK_SPACE;
        case XK_Prior: return VK_PRIOR;
        case XK_Next: return VK_NEXT;
        case XK_End: return VK_END;
        case XK_Home: return VK_HOME;
        case XK_Left: return VK_LEFT;
        case XK_Up: return VK_UP;
        case XK_Right: return VK_RIGHT;
        case XK_Down: return VK_DOWN;
        case XK_Insert: return VK_INSERT;
        case XK_Delete: return VK_DELETE;
        case XK_F11: return VK_F11;
        default: return 0;
    }
}

void sendToRoot(Atom type, unsigned long window, long a, long b, long c, long d, long e) {
    Global& g = G();
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = window;
    ev.xclient.message_type = type;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = a;
    ev.xclient.data.l[1] = b;
    ev.xclient.data.l[2] = c;
    ev.xclient.data.l[3] = d;
    ev.xclient.data.l[4] = e;
    XSendEvent(g.dpy, g.root, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(g.dpy);
}

}  // namespace

struct Window::X {
    XIC ic = nullptr;
    int w = 1, h = 1;  // in pixels
    bool mapped = false;
    uint64_t lastClick = 0;
    int lastClickX = -100, lastClickY = -100;
    HCURSOR shape = -1;
    bool alpha = false;        // the picture has its own opacity: the corners are left transparent
    uint64_t nextAnimation = 0;
    bool focusWanted = false;  // the keyboard is asked for once the window is on the screen
    XSizeHints sizes{};        // what the desktop is told about the size and the place
};

namespace {
std::atomic<bool> gAttachRefused{false};
int noteAttachRefusal(::Display*, XErrorEvent*) {
    gAttachRefused = true;
    return 0;
}

void dropShared(Global& g) {
    if (!g.shared) return;
    XShmDetach(g.dpy, &g.segment);
    XSync(g.dpy, False);
    g.shared->data = nullptr;
    XDestroyImage(g.shared);
    ::shmdt(g.segment.shmaddr);
    g.shared = nullptr;
}

// The shared picture, at least `width` x `height`; null if the server is not on this computer or offers none.
XImage* sharedPicture(Global& g, int width, int height) {
    if (g.noShared) return nullptr;
    if (g.shared && g.shared->width >= width && g.shared->height >= height) return g.shared;
    if (!XShmQueryExtension(g.dpy)) {
        g.noShared = true;
        return nullptr;
    }
    // room to grow, so that a window being resized does not ask for a new one at every step
    const int w = (std::max(width, g.shared ? g.shared->width : 0) + 63) & ~63;
    const int h = (std::max(height, g.shared ? g.shared->height : 0) + 63) & ~63;
    dropShared(g);
    XImage* image = XShmCreateImage(g.dpy, DefaultVisual(g.dpy, g.screen), static_cast<unsigned>(DefaultDepth(g.dpy, g.screen)), ZPixmap,
                                    nullptr, &g.segment, static_cast<unsigned>(w), static_cast<unsigned>(h));
    if (!image || image->bits_per_pixel != 32) {
        if (image) XDestroyImage(image);
        g.noShared = true;
        return nullptr;
    }
    g.segment.shmid = ::shmget(IPC_PRIVATE, static_cast<size_t>(image->bytes_per_line) * h, IPC_CREAT | 0600);
    void* memory = g.segment.shmid >= 0 ? ::shmat(g.segment.shmid, nullptr, 0) : reinterpret_cast<void*>(-1);
    bool ok = memory != reinterpret_cast<void*>(-1);
    if (ok) {
        g.segment.shmaddr = image->data = static_cast<char*>(memory);
        g.segment.readOnly = False;
        XSync(g.dpy, False);
        gAttachRefused = false;
        auto* previous = XSetErrorHandler(noteAttachRefusal);
        ok = XShmAttach(g.dpy, &g.segment) != 0;
        XSync(g.dpy, False);
        XSetErrorHandler(previous);
        ok = ok && !gAttachRefused;
    }
    if (g.segment.shmid >= 0) ::shmctl(g.segment.shmid, IPC_RMID, nullptr);  // goes away with its last user
    if (!ok) {
        if (memory != reinterpret_cast<void*>(-1)) ::shmdt(memory);
        image->data = nullptr;
        XDestroyImage(image);
        g.noShared = true;
        return nullptr;
    }
    g.shared = image;
    return image;
}
}  // namespace

namespace {

// A frame of a window with its own opacity. What falls outside the radius of its corners is made nothing,
// whatever was drawn there: the edge itself is that of what was drawn, which is already smooth.
bool presentRounded(Global& g, unsigned long window, int radius, const uint8_t* bgra, int width, int height, int stride) {
    static std::vector<uint8_t> frame;  // the interface thread only
    frame.resize(static_cast<size_t>(width) * height * 4);
    for (int row = 0; row < height; ++row)
        std::memcpy(frame.data() + static_cast<size_t>(row) * width * 4, bgra + static_cast<size_t>(row) * stride,
                    static_cast<size_t>(width) * 4);
    const int r = std::max(0, std::min({radius, width / 2, height / 2}));
    for (int y = 0; y < r; ++y)
        for (int x = 0; x < r; ++x) {
            const float dx = r - x - 0.5f, dy = r - y - 0.5f;
            const float keep = std::clamp(r - std::sqrt(dx * dx + dy * dy) + 1.0f, 0.0f, 1.0f);
            if (keep >= 1.0f) continue;
            for (const int py : {y, height - 1 - y})
                for (const int px : {x, width - 1 - x}) {
                    uint8_t* p = &frame[(static_cast<size_t>(py) * width + px) * 4];
                    // the colours are already multiplied by the opacity: all four together
                    for (int c = 0; c < 4; ++c) p[c] = static_cast<uint8_t>(p[c] * keep + 0.5f);
                }
        }
    XImage* image = XCreateImage(g.dpy, g.alphaVisual, 32, ZPixmap, 0, reinterpret_cast<char*>(frame.data()),
                                 static_cast<unsigned>(width), static_cast<unsigned>(height), 32, width * 4);
    if (!image) return false;
    const GC gc = XCreateGC(g.dpy, window, 0, nullptr);
    XPutImage(g.dpy, window, gc, image, 0, 0, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height));
    image->data = nullptr;
    XDestroyImage(image);
    XFreeGC(g.dpy, gc);
    XSync(g.dpy, False);
    return true;
}

}  // namespace

bool presentSurface(HWND window, const uint8_t* bgra, int width, int height, int stride) {
    Global& g = G();
    if (!g.dpy || !window || width <= 0 || height <= 0) return false;
    if (const auto it = g.rounded.find(window); it != g.rounded.end())
        return presentRounded(g, window, it->second, bgra, width, height, stride);
    // the picture is opaque 0xAARRGGBB in memory as B, G, R, A: what a 24 bit screen takes as B, G, R, unused
    GC gc = XCreateGC(g.dpy, window, 0, nullptr);
    if (XImage* shared = sharedPicture(g, width, height)) {
        for (int row = 0; row < height; ++row)
            std::memcpy(shared->data + static_cast<size_t>(row) * shared->bytes_per_line, bgra + static_cast<size_t>(row) * stride,
                        static_cast<size_t>(width) * 4);
        XShmPutImage(g.dpy, window, gc, shared, 0, 0, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height), False);
    } else {
        XImage* image = XCreateImage(g.dpy, DefaultVisual(g.dpy, g.screen), static_cast<unsigned>(DefaultDepth(g.dpy, g.screen)), ZPixmap,
                                     0, const_cast<char*>(reinterpret_cast<const char*>(bgra)), static_cast<unsigned>(width),
                                     static_cast<unsigned>(height), 32, stride);
        if (!image) {
            XFreeGC(g.dpy, gc);
            return false;
        }
        XPutImage(g.dpy, window, gc, image, 0, 0, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height));
        image->data = nullptr;
        XDestroyImage(image);
    }
    XFreeGC(g.dpy, gc);
    // until the server has taken the picture: a program that draws faster than the server only piles
    // pictures up in front of it, and what is seen falls behind what happens
    XSync(g.dpy, False);
    return true;
}

void setPointerShape(HCURSOR shape) {
    if (!gDrawing || !gDrawing->hwnd()) return;
    (void)shape;  // applied by the window itself after the frame (it knows the previous shape)
}

HCURSOR createPointerShape(const uint8_t* bgra, int width, int height, int hotX, int hotY) {
    Global& g = G();
    if (!g.dpy || width <= 0 || height <= 0 || width > 256 || height > 256) return 0;
    XRenderPictFormat* format = XRenderFindStandardFormat(g.dpy, PictStandardARGB32);
    if (!format) return 0;
    // XRender wants the colours already multiplied by their opacity
    auto* pixels = static_cast<uint32_t*>(std::malloc(static_cast<size_t>(width) * height * 4));
    if (!pixels) return 0;
    for (int i = 0; i < width * height; ++i) {
        const uint8_t* p = bgra + static_cast<size_t>(i) * 4;
        const uint32_t a = p[3];
        pixels[i] = a << 24 | (p[2] * a / 255) << 16 | (p[1] * a / 255) << 8 | (p[0] * a / 255);
    }
    XImage* image = XCreateImage(g.dpy, nullptr, 32, ZPixmap, 0, reinterpret_cast<char*>(pixels), static_cast<unsigned>(width),
                                 static_cast<unsigned>(height), 32, 0);
    if (!image) {
        std::free(pixels);
        return 0;
    }
    const Pixmap pixmap = XCreatePixmap(g.dpy, g.root, static_cast<unsigned>(width), static_cast<unsigned>(height), 32);
    const GC gc = XCreateGC(g.dpy, pixmap, 0, nullptr);
    XPutImage(g.dpy, pixmap, gc, image, 0, 0, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height));
    const Picture picture = XRenderCreatePicture(g.dpy, pixmap, format, 0, nullptr);
    const Cursor cursor = XRenderCreateCursor(g.dpy, picture, static_cast<unsigned>(std::clamp(hotX, 0, width - 1)),
                                              static_cast<unsigned>(std::clamp(hotY, 0, height - 1)));
    XRenderFreePicture(g.dpy, picture);
    XFreeGC(g.dpy, gc);
    XFreePixmap(g.dpy, pixmap);
    XDestroyImage(image);  // frees the pixels too
    if (!cursor) return 0;
    const int id = g.nextShape++;
    g.made[id] = cursor;
    return id;
}

void destroyPointerShape(HCURSOR shape) {
    Global& g = G();
    const auto it = g.made.find(shape);
    if (it == g.made.end()) return;
    if (g.dpy) XFreeCursor(g.dpy, it->second);  // a window that wears it keeps it until it changes
    g.made.erase(it);
}

Window::Window() : ui_(canvas_) {}

Window::~Window() { destroy(); }

void Window::noteOrigin(bool pointer, bool key) {
    if (!pointer && !key) return;
    const bool remote = input::currentMessageIsRemote();
    if (key) remoteKey_ = remote;
    remoteAction_ = remote;
    ui_.in.remote |= remote;
}

namespace {
// Whether the screen is composed, so that what is transparent in a window is seen through: XWayland always
// (the Wayland desktop composes), else a program that says it does
bool composed(::Display* d) {
    if (x11::underWayland()) return true;
    char name[32];
    std::snprintf(name, sizeof name, "_NET_WM_CM_S%d", DefaultScreen(d));
    return XGetSelectionOwner(d, XInternAtom(d, name, False)) != None;
}

// Cuts the window to a rectangle with rounded corners (the shape extension of X). As ShapeBounding what is
// outside is not part of the window, so what is beneath shows and takes the mouse; as ShapeInput only the
// mouse goes through there, for a window whose corners are transparent by themselves.
void roundOutline(::Display* d, unsigned long window, int w, int h, int radius, int kind) {
    int event = 0, error = 0;
    if (w <= 0 || h <= 0 || !XShapeQueryExtension(d, &event, &error)) return;
    const int r = std::max(0, std::min({radius, w / 2, h / 2}));
    const Pixmap mask = XCreatePixmap(d, window, static_cast<unsigned>(w), static_cast<unsigned>(h), 1);
    const GC gc = XCreateGC(d, mask, 0, nullptr);
    XSetForeground(d, gc, 0);
    XFillRectangle(d, mask, gc, 0, 0, static_cast<unsigned>(w), static_cast<unsigned>(h));
    XSetForeground(d, gc, 1);
    XFillRectangle(d, mask, gc, r, 0, static_cast<unsigned>(w - 2 * r), static_cast<unsigned>(h));
    XFillRectangle(d, mask, gc, 0, r, static_cast<unsigned>(w), static_cast<unsigned>(h - 2 * r));
    const unsigned d2 = static_cast<unsigned>(2 * r);
    if (r > 0)
        for (const int x : {0, w - 2 * r - 1})
            for (const int y : {0, h - 2 * r - 1}) XFillArc(d, mask, gc, x, y, d2, d2, 0, 360 * 64);
    XShapeCombineMask(d, window, kind, 0, 0, mask, ShapeSet);
    XFreeGC(d, gc);
    XFreePixmap(d, mask);
}
}  // namespace

bool Window::create(const WindowOptions& options) {
    ::Display* d = openDisplay();
    if (!d) return false;
    Global& g = G();
    options_ = options;
    x_ = std::make_unique<X>();
    const float s = g.scale;
    canvas_.setScale(s);
    const int sw = DisplayWidth(d, g.screen), sh = DisplayHeight(d, g.screen);
    int w = std::min(static_cast<int>(options.width * s), sw), h = std::min(static_cast<int>(options.height * s), sh);
    XSetWindowAttributes a{};
    a.background_pixel = 0x1B181C;
    a.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                   PointerMotionMask | LeaveWindowMask | FocusChangeMask | VisibilityChangeMask;
    a.bit_gravity = NorthWestGravity;
    unsigned long set = CWBackPixel | CWEventMask | CWBitGravity;
    // Rounded corners: with opacity of its own where the screen is composed, which gives smooth corners and
    // also holds where the shape of a window is not looked at (niri, with xwayland-satellite: the corners cut
    // out that way stayed there, as triangles of another colour). Else the window is cut to its shape.
    x_->alpha = options.corner > 0 && g.alphaVisual && composed(d);
    if (x_->alpha) {
        a.background_pixel = 0;  // nothing, until the first frame
        a.border_pixel = 0;
        a.colormap = g.alphaMap;
        set |= CWBorderPixel | CWColormap;
    }
    hwnd_ = XCreateWindow(d, options.owner ? options.owner : g.root, (sw - w) / 2, (sh - h) / 2, static_cast<unsigned>(w), static_cast<unsigned>(h), 0,
                          x_->alpha ? 32 : CopyFromParent, InputOutput, x_->alpha ? g.alphaVisual : CopyFromParent, set, &a);
    if (!hwnd_) return false;
    if (x_->alpha) g.rounded[hwnd_] = static_cast<int>(options.corner * s);
    if (options.clickThrough) {
        // a mark over the desktop: not managed by the desktop, nothing of it takes the mouse, and nothing of
        // it shows until it is cut to a shape
        XSetWindowAttributes loose{};
        loose.override_redirect = True;
        XChangeWindowAttributes(d, hwnd_, CWOverrideRedirect, &loose);
        XShapeCombineRectangles(d, hwnd_, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);
        XShapeCombineRectangles(d, hwnd_, ShapeBounding, 0, 0, nullptr, 0, ShapeSet, Unsorted);
    }
    x_->w = w;
    x_->h = h;
    // title, class, close button
    XStoreName(d, hwnd_, narrow(options.title).c_str());
    const std::string title = narrow(options.title);
    XChangeProperty(d, hwnd_, g.netWmName, g.utf8, 8, PropModeReplace, reinterpret_cast<const unsigned char*>(title.c_str()), static_cast<int>(title.size()));
    XClassHint hint{const_cast<char*>("felidesk"), const_cast<char*>("FeliDesk")};
    XSetClassHint(d, hwnd_, &hint);
    XSetWMProtocols(d, hwnd_, &g.wmDelete, 1);
    // smallest size; a window the person cannot resize has one size, said as smallest and largest alike.
    // Desktops that arrange windows by themselves (niri, Sway, i3, Hyprland) float such a window: with two
    // different sizes they took it for an ordinary one and stretched it over a column or the screen.
    XSizeHints sizes{};
    sizes.flags = PMinSize;
    sizes.min_width = std::min(static_cast<int>(options.minWidth * s), sw);
    sizes.min_height = std::min(static_cast<int>(options.minHeight * s), sh);
    if (!options.resizable) {
        sizes.flags |= PMaxSize;
        sizes.min_width = sizes.max_width = w;
        sizes.min_height = sizes.max_height = h;
    }
    x_->sizes = sizes;
    XSetWMNormalHints(d, hwnd_, &x_->sizes);
    if (options.customFrame) {
        // no frame of the desktop: the window draws its own title bar (MWM_HINTS_DECORATIONS, none)
        struct { unsigned long flags, functions, decorations; long input; unsigned long status; } motif = {2, 0, 0, 0, 0};
        XChangeProperty(d, hwnd_, g.motif, g.motif, 32, PropModeReplace, reinterpret_cast<unsigned char*>(&motif), 5);
    }
    Atom type = options.toolWindow ? g.utility : g.normalType;
    XChangeProperty(d, hwnd_, g.windowType, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char*>(&type), 1);
    Atom states[2];
    int count = 0;
    if (options.topmost) states[count++] = g.above;
    if (options.toolWindow) states[count++] = g.skipTaskbar;
    if (count) XChangeProperty(d, hwnd_, g.wmState, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char*>(states), count);
    if (options.noActivate) {
        XWMHints wm{};
        wm.flags = InputHint;
        wm.input = False;
        XSetWMHints(d, hwnd_, &wm);
    }
    if (g.xim)
        x_->ic = XCreateIC(g.xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, hwnd_, XNFocusWindow, hwnd_, nullptr);
    g.windows[hwnd_] = this;
    g.order.push_back(hwnd_);
    if (options.acceptDrops) {
        // XDND, version 5: other programs may offer what is dragged over this window
        const Atom version = 5;
        XChangeProperty(d, hwnd_, XInternAtom(d, "XdndAware", False), XA_ATOM, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(&version), 1);
    }
    if (options.corner > 0) roundOutline(d, hwnd_, w, h, static_cast<int>(options.corner * s), x_->alpha ? ShapeInput : ShapeBounding);
    canvas_.attach(hwnd_, options.transparent);
    canvas_.resize(w, h);
    ui_.window = hwnd_;
    return true;
}

void Window::show(bool activate) {
    if (!hwnd_) return;
    Global& g = G();
    if (!x_->mapped) {
        XMapRaised(g.dpy, hwnd_);
        x_->mapped = true;
    }
    wanted_ = true;
    XFlush(g.dpy);
    if (activate) bringToFront();
}

void Window::hide() {
    if (!hwnd_ || !x_->mapped) return;
    XUnmapWindow(G().dpy, hwnd_);
    x_->mapped = false;
    XFlush(G().dpy);
}

bool Window::visible() const { return hwnd_ && x_ && x_->mapped; }

void Window::invalidate() {
    wanted_ = true;
    wakeWindowEvents();
}

void Window::cutOutline(const std::vector<POINT>& polygon, const RECT& rounded, int radius) {
    if (!hwnd_) return;
    ::Display* d = G().dpy;
    const unsigned w = static_cast<unsigned>(std::max(1, x_->w)), h = static_cast<unsigned>(std::max(1, x_->h));
    const Pixmap mask = XCreatePixmap(d, hwnd_, w, h, 1);
    const GC gc = XCreateGC(d, mask, 0, nullptr);
    XSetForeground(d, gc, 0);
    XFillRectangle(d, mask, gc, 0, 0, w, h);
    XSetForeground(d, gc, 1);
    if (polygon.size() >= 3) {
        std::vector<XPoint> points;
        for (const POINT& p : polygon) points.push_back({static_cast<short>(p.x), static_cast<short>(p.y)});
        points.push_back(points.front());
        XFillPolygon(d, mask, gc, points.data(), static_cast<int>(points.size()), Nonconvex, CoordModeOrigin);
        XSetLineAttributes(d, gc, 3, LineSolid, CapRound, JoinRound);  // the edge around it
        XDrawLines(d, mask, gc, points.data(), static_cast<int>(points.size()), CoordModeOrigin);
    }
    const int rw = static_cast<int>(rounded.right - rounded.left), rh = static_cast<int>(rounded.bottom - rounded.top);
    if (rw > 0 && rh > 0) {
        const int r = std::max(0, std::min({radius, rw / 2, rh / 2})), x = static_cast<int>(rounded.left), y = static_cast<int>(rounded.top);
        XFillRectangle(d, mask, gc, x + r, y, static_cast<unsigned>(std::max(0, rw - 2 * r)), static_cast<unsigned>(rh));
        XFillRectangle(d, mask, gc, x, y + r, static_cast<unsigned>(rw), static_cast<unsigned>(std::max(0, rh - 2 * r)));
        const unsigned d2 = static_cast<unsigned>(2 * r);
        if (r > 0)
            for (const int cx : {x, x + rw - 2 * r - 1})
                for (const int cy : {y, y + rh - 2 * r - 1}) XFillArc(d, mask, gc, cx, cy, d2, d2, 0, 360 * 64);
    }
    XShapeCombineMask(d, hwnd_, ShapeBounding, 0, 0, mask, ShapeSet);
    XFreeGC(d, gc);
    XFreePixmap(d, mask);
}

void Window::moveTo(int x, int y) {
    if (!hwnd_) return;
    // said to be wanted by the person: desktops that place new windows by themselves then leave it there
    x_->sizes.flags |= USPosition | PPosition;
    x_->sizes.x = x;
    x_->sizes.y = y;
    XSetWMNormalHints(G().dpy, hwnd_, &x_->sizes);
    XMoveWindow(G().dpy, hwnd_, x, y);
    XFlush(G().dpy);
}

void Window::setTitle(const std::wstring& title) {
    if (!hwnd_) return;
    Global& g = G();
    const std::string t = narrow(title);
    XStoreName(g.dpy, hwnd_, t.c_str());
    XChangeProperty(g.dpy, hwnd_, g.netWmName, g.utf8, 8, PropModeReplace, reinterpret_cast<const unsigned char*>(t.c_str()), static_cast<int>(t.size()));
    XFlush(g.dpy);
}

void Window::setFullscreen(bool on) {
    if (!hwnd_ || on == fullscreen_) return;
    Global& g = G();
    fullscreen_ = on;
    sendToRoot(g.wmState, hwnd_, on ? 1 : 0, static_cast<long>(XInternAtom(g.dpy, "_NET_WM_STATE_FULLSCREEN", False)), 0, 1, 0);
}

// "Demands attention" in the language of the desktop: the taskbar entry blinks
void Window::requestAttention() {
    if (!hwnd_) return;
    Global& g = G();
    sendToRoot(g.wmState, hwnd_, 1, static_cast<long>(XInternAtom(g.dpy, "_NET_WM_STATE_DEMANDS_ATTENTION", False)), 0, 1, 0);
}

void Window::bringToFront() {
    if (!hwnd_) return;
    Global& g = G();
    XRaiseWindow(g.dpy, hwnd_);
    sendToRoot(g.netActive, hwnd_, 1, CurrentTime, 0, 0, 0);
    x_->focusWanted = true;
    focusIfShown();
    XFlush(g.dpy);
}

// The keyboard can be given only to a window that is on the screen, and a desktop shows a window a moment
// after the program asks: until then the wish is kept, and granted when the window appears.
void Window::focusIfShown() {
    if (!hwnd_ || !x_->focusWanted) return;
    Global& g = G();
    XWindowAttributes a{};
    if (!XGetWindowAttributes(g.dpy, hwnd_, &a) || a.map_state != IsViewable) return;
    x_->focusWanted = false;
    XSetInputFocus(g.dpy, hwnd_, RevertToParent, CurrentTime);
}

void Window::destroy() {
    if (!hwnd_) return;
    Global& g = G();
    const unsigned long id = hwnd_;
    hwnd_ = 0;
    canvas_.reset();
    if (x_ && x_->ic) XDestroyIC(x_->ic);
    g.windows.erase(id);
    g.rounded.erase(id);
    g.order.erase(std::remove(g.order.begin(), g.order.end(), id), g.order.end());
    XDestroyWindow(g.dpy, id);
    XFlush(g.dpy);
    x_.reset();
    onDestroyed();
}

void Window::resizeToDips(float width, float height) {
    if (!hwnd_) return;
    const int w = static_cast<int>(width * dpiScale()), h = static_cast<int>(height * dpiScale());
    if (!options_.resizable) {
        // the limits the desktop was told move with the size, or it would refuse the new one
        x_->sizes.flags |= PMinSize | PMaxSize;
        x_->sizes.min_width = x_->sizes.max_width = w;
        x_->sizes.min_height = x_->sizes.max_height = h;
        XSetWMNormalHints(G().dpy, hwnd_, &x_->sizes);
    }
    XResizeWindow(G().dpy, hwnd_, static_cast<unsigned>(w), static_cast<unsigned>(h));
    XFlush(G().dpy);
}

void Window::renderFrame() {
    if (!hwnd_ || inFrame_ || !visible()) {
        if (inFrame_) wanted_ = true;
        if (hwnd_ && !inFrame_) ui_.in.endFrame();
        return;
    }
    inFrame_ = true;
    gDrawing = this;
    try {
        canvas_.resize(x_->w, x_->h);
        canvas_.begin();
        ui_.beginFrame();
        if (x_->alpha) canvas_.clear(Color(0u, 0.0f));
        if (!options_.transparent)
            background(canvas_);
        else if (!x_->alpha)
            canvas_.clear(Color(theme::kPanel));
        draw(ui_);
        ui_.endFrame();
        if (canvas_.end(vsync_)) presented();
    } catch (const std::exception& e) {
        FD_ERROR("rendering failed: {}", e.what());
        canvas_.reset();
    }
    gDrawing = nullptr;
    ui_.in.endFrame();
    inFrame_ = false;
    wanted_ = false;
    // the pointer shape the content asked for
    if (hwnd_ && x_ && ui_.cursor() != x_->shape) {
        x_->shape = ui_.cursor();
        const auto made = G().made.find(x_->shape);
        const Cursor shape = made != G().made.end() ? made->second : G().cursors[std::clamp<int>(x_->shape, 0, 6)];
        XDefineCursor(G().dpy, hwnd_, shape);
        XFlush(G().dpy);
    }
    // actions run outside the frame: they may open dialogs or destroy windows
    auto actions = ui_.takeActions();
    animating_ = ui_.animating();
    if (!actions.empty()) wanted_ = true;
    for (auto& a : actions) a();  // `this` may be gone after this loop
}

void Window::paintIfWanted() {
    if (hwnd_ && (wanted_ || (animating_ && nowMs() >= x_->nextAnimation))) {
        if (animating_) x_->nextAnimation = nowMs() + 33;
        renderFrame();
    }
}

void Window::background(Canvas& c) { c.backdrop(); }

float Window::windowButtons(Ui& ui, const Rect& bar, bool minimize, bool maximize) {
    float x = bar.right() - 14;
    auto place = [&](const char* id, const char* iconPath, std::wstring_view tip, bool danger) {
        x -= 34;
        const Rect r{x, bar.cy() - 17, 34, 34};
        const bool click = ui.iconButton(id, r, iconPath, tip, danger && ui.hovered(r) ? ButtonKind::Danger : ButtonKind::Ghost);
        x -= 6;
        return click;
    };
    if (place("win.close", icon::kClose, L"", true)) ui.defer([this] { handle(WM_CLOSE, 0, 0); });
    if (maximize) {
        if (place("win.max", maximized_ ? icon::kRestore : icon::kMaximize, L"", false))
            ui.defer([this] {
                Global& g = G();
                maximized_ = !maximized_;
                sendToRoot(g.wmState, hwnd_, 2, static_cast<long>(g.maxV), static_cast<long>(g.maxH), 1, 0);
            });
    }
    if (minimize && place("win.min", icon::kMinimize, L"", false))
        ui.defer([this] { XIconifyWindow(G().dpy, hwnd_, G().screen); XFlush(G().dpy); });
    return bar.right() - x;
}

LRESULT Window::handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_KEYDOWN:
            // the second parameter of the low bits: 1 shift, 2 control
            ui_.in.keys.push_back({static_cast<UINT>(w), (l & 1) != 0, (l & 2) != 0});
            wanted_ = true;
            return 0;
        case WM_CHAR:
            if (w >= 32 && w != 127) {
                ui_.in.chars += static_cast<wchar_t>(w);
                wanted_ = true;
            }
            return 0;
        case WM_CLOSE:
            onClose();
            return 0;
    }
    return 0;
}

// ---- events

namespace {

// Where the edge or the bar of a window with its own frame was pressed: the direction for the desktop, or -1
int frameDirection(Window&, const WindowOptions& o, int px, int py, int w, int h, float scale, bool interactive, bool zoomed) {
    if (o.resizable && !zoomed) {
        const int border = static_cast<int>(6 * scale);
        const bool left = px < border, right = px >= w - border, top = py < border, bottom = py >= h - border;
        if (top && left) return 0;
        if (top && right) return 2;
        if (bottom && right) return 4;
        if (bottom && left) return 6;
        if (top) return 1;
        if (right) return 3;
        if (bottom) return 5;
        if (left) return 7;
    }
    if (py >= 0 && py < o.titleBar * scale && !interactive) return 8;  // move
    return -1;
}

// The files named by a list of addresses ("file:///home/me/a%20b.txt", one to a line). Only files of
// this computer: an address of another host, or of another kind, is left out.
std::vector<std::wstring> filesOfUriList(const std::string& list) {
    std::vector<std::wstring> out;
    char host[256] = {};
    ::gethostname(host, sizeof host - 1);
    size_t start = 0;
    while (start < list.size() && out.size() < 1000) {
        size_t end = list.find('\n', start);
        if (end == std::string::npos) end = list.size();
        std::string line = list.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) line.pop_back();
        if (line.rfind("file://", 0) != 0) continue;
        const size_t slash = line.find('/', 7);
        if (slash == std::string::npos) continue;
        const std::string where = line.substr(7, slash - 7);
        if (!where.empty() && where != "localhost" && where != host) continue;
        std::string path;
        bool whole = true;
        for (size_t i = slash; i < line.size(); ++i) {
            if (line[i] != '%') {
                path += line[i];
                continue;
            }
            auto digit = [](char c) {
                return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            };
            const int a = i + 2 < line.size() ? digit(line[i + 1]) : -1, b = a >= 0 ? digit(line[i + 2]) : -1;
            if (b < 0 || a * 16 + b == 0) {
                whole = false;
                break;
            }
            path += static_cast<char>(a * 16 + b);
            i += 2;
        }
        if (!whole) continue;
        const std::wstring wide = widen(path);
        // a name that cannot be written as text without changing it would name another file
        if (narrow(wide) == path) out.push_back(wide);
    }
    return out;
}

}  // namespace

bool Window::onDrag(void* raw) {
    XEvent& e = *static_cast<XEvent*>(raw);
    if (!options_.acceptDrops) return false;
    ::Display* d = G().dpy;
    auto atom = [d](const char* name) { return XInternAtom(d, name, False); };
    const Atom uris = atom("text/uri-list"), selection = atom("XdndSelection"), data = atom("FELIDESK_DROP"),
               copy = atom("XdndActionCopy");
    auto tell = [&](const char* what, long one, long two, long three, long four) {
        if (!dragSource_) return;
        XEvent m{};
        m.xclient.type = ClientMessage;
        m.xclient.window = dragSource_;
        m.xclient.message_type = atom(what);
        m.xclient.format = 32;
        m.xclient.data.l[0] = static_cast<long>(hwnd_);
        m.xclient.data.l[1] = one;
        m.xclient.data.l[2] = two;
        m.xclient.data.l[3] = three;
        m.xclient.data.l[4] = four;
        XSendEvent(d, dragSource_, False, NoEventMask, &m);
        XFlush(d);
    };
    auto finished = [&](bool taken) {
        tell("XdndFinished", taken ? 1 : 0, taken ? static_cast<long>(copy) : 0, 0, 0);
        dragSource_ = 0;
        dropPending_ = false;
    };
    if (e.type == ClientMessage) {
        const Atom type = e.xclient.message_type;
        const long* l = e.xclient.data.l;
        if (type == atom("XdndEnter")) {
            dragSource_ = static_cast<unsigned long>(l[0]);
            dragHasFiles_ = false;
            dropPending_ = false;
            if (l[1] & 1) {  // more than three kinds: the list is on the source
                Atom kind;
                int format;
                unsigned long count = 0, left = 0;
                unsigned char* list = nullptr;
                if (XGetWindowProperty(d, dragSource_, atom("XdndTypeList"), 0, 1024, False, XA_ATOM, &kind, &format, &count, &left,
                                       &list) == Success &&
                    list && format == 32)
                    for (unsigned long i = 0; i < count; ++i) dragHasFiles_ |= reinterpret_cast<Atom*>(list)[i] == uris;
                if (list) XFree(list);
            } else {
                for (int i = 2; i <= 4; ++i) dragHasFiles_ |= static_cast<Atom>(l[i]) == uris;
            }
            return true;
        }
        if (type == atom("XdndPosition")) {
            dragSource_ = static_cast<unsigned long>(l[0]);
            const bool yes = dragHasFiles_ && acceptsDrop();
            // wanted again as the pointer moves: the answer may change
            tell("XdndStatus", (yes ? 1 : 0) | 2, 0, 0, yes ? static_cast<long>(copy) : 0);
            return true;
        }
        if (type == atom("XdndLeave")) {
            dragSource_ = 0;
            return true;
        }
        if (type == atom("XdndDrop")) {
            dragSource_ = static_cast<unsigned long>(l[0]);
            if (!dragHasFiles_ || !acceptsDrop()) {
                finished(false);
                return true;
            }
            noteOrigin(true, false);
            dropPending_ = true;
            XConvertSelection(d, selection, uris, data, hwnd_, static_cast<Time>(l[2]));
            XFlush(d);
            return true;
        }
        return false;
    }
    if (e.type == SelectionNotify && e.xselection.selection == selection) {
        if (!dropPending_) return true;
        std::string list;
        if (e.xselection.property != None) {
            Atom kind;
            int format = 0;
            unsigned long count = 0, left = 0;
            unsigned char* bytes = nullptr;
            // a list longer than this (or sent in pieces) is not taken: no thousand files are dragged at once
            if (XGetWindowProperty(d, hwnd_, data, 0, 1 << 18, True, AnyPropertyType, &kind, &format, &count, &left, &bytes) ==
                    Success &&
                bytes && format == 8 && !left)
                list.assign(reinterpret_cast<char*>(bytes), count);
            if (bytes) XFree(bytes);
        }
        const std::vector<std::wstring> files = filesOfUriList(list);
        finished(!files.empty());
        if (!files.empty() && acceptsDrop()) onDrop(files);
        wanted_ = true;
        return true;
    }
    return false;
}

void Window::onEvent(void* raw) {
    XEvent& e = *static_cast<XEvent*>(raw);
    Global& g = G();
    if (onDrag(raw)) return;
    if (onRaw(raw)) return;
    const float s = dpiScale();
    auto position = [&](int px, int py) {
        ui_.in.x = px / s;
        ui_.in.y = py / s;
    };
    switch (e.type) {
        case Expose:
            focusIfShown();
            wanted_ = true;
            break;
        case ConfigureNotify:
            if (e.xconfigure.width != x_->w || e.xconfigure.height != x_->h) {
                x_->w = e.xconfigure.width;
                x_->h = e.xconfigure.height;
                canvas_.resize(x_->w, x_->h);
                if (options_.corner > 0)
                    roundOutline(G().dpy, hwnd_, x_->w, x_->h, static_cast<int>(options_.corner * s), x_->alpha ? ShapeInput : ShapeBounding);
            }
            wanted_ = true;
            break;
        case MapNotify:
            x_->mapped = true;
            if (x_->focusWanted) sendToRoot(G().netActive, hwnd_, 1, CurrentTime, 0, 0, 0);
            focusIfShown();
            wanted_ = true;
            break;
        case VisibilityNotify:
            focusIfShown();
            break;
        case UnmapNotify:
            x_->mapped = false;
            break;
        case MotionNotify:
            position(e.xmotion.x, e.xmotion.y);
            // the release of a press can be taken by the desktop: what moves with no button held holds none
            if (!(e.xmotion.state & Button1Mask)) ui_.in.down = false;
            wanted_ = true;
            break;
        case LeaveNotify:
            if (!ui_.in.down) {
                ui_.in.x = ui_.in.y = -10000;
                wanted_ = true;
            }
            break;
        case FocusIn:
        case FocusOut:
            wanted_ = true;
            break;
        case ButtonPress:
        case ButtonRelease: {
            const bool press = e.type == ButtonPress;
            const unsigned b = e.xbutton.button;
            position(e.xbutton.x, e.xbutton.y);
            noteOrigin(true, false);
            if (b == 1) {
                if (press && options_.customFrame) {
                    const bool interactive = ui_.isInteractive(e.xbutton.x / s, e.xbutton.y / s);
                    const int dir = frameDirection(*this, options_, e.xbutton.x, e.xbutton.y, x_->w, x_->h, s, interactive, maximized_);
                    if (dir == 8 && nowMs() - x_->lastClick < 400 && options_.resizable) {
                        maximized_ = !maximized_;
                        sendToRoot(g.wmState, hwnd_, 2, static_cast<long>(g.maxV), static_cast<long>(g.maxH), 1, 0);
                        x_->lastClick = 0;
                        break;
                    }
                    if (dir >= 0) {
                        x_->lastClick = nowMs();
                        XUngrabPointer(g.dpy, CurrentTime);
                        sendToRoot(g.moveResize, hwnd_, e.xbutton.x_root, e.xbutton.y_root, dir, 1, 1);
                        break;
                    }
                }
                if (press) {
                    const uint64_t now = nowMs();
                    const bool near = std::abs(e.xbutton.x - x_->lastClickX) <= 4 && std::abs(e.xbutton.y - x_->lastClickY) <= 4;
                    ui_.in.doubleClick = near && now - x_->lastClick < 400;
                    x_->lastClick = now;
                    x_->lastClickX = e.xbutton.x;
                    x_->lastClickY = e.xbutton.y;
                    ui_.in.down = ui_.in.pressed = true;
                } else {
                    ui_.in.down = false;
                    ui_.in.released = true;
                }
            } else if (press && (b == 4 || b == 5)) {
                ui_.in.wheel = b == 4 ? 1.0f : -1.0f;
            }
            wanted_ = true;
            break;
        }
        case KeyPress: {
            noteOrigin(false, true);
            char buf[64];
            KeySym sym = NoSymbol;
            int length = 0;
            Status status = 0;
            if (x_->ic)
                length = Xutf8LookupString(x_->ic, &e.xkey, buf, sizeof buf - 1, &sym, &status);
            else
                length = XLookupString(&e.xkey, buf, sizeof buf - 1, &sym, nullptr);
            if (x_->ic && (status == XLookupChars)) sym = NoSymbol;
            if (sym == NoSymbol && !x_->ic) XLookupString(&e.xkey, buf, 0, &sym, nullptr);
            if (sym == NoSymbol) sym = XLookupKeysym(&e.xkey, 0);
            const bool shift = (e.xkey.state & ShiftMask) != 0, ctrl = (e.xkey.state & ControlMask) != 0;
            if (const unsigned vk = virtualKey(sym)) handle(WM_KEYDOWN, vk, (shift ? 1 : 0) | (ctrl ? 2 : 0));
            if (!ctrl && length > 0 && status != XBufferOverflow) {
                const std::wstring text = widen(std::string_view(buf, static_cast<size_t>(length)));
                for (wchar_t c : text) handle(WM_CHAR, static_cast<WPARAM>(c), 0);
            }
            wanted_ = true;
            break;
        }
        case ClientMessage:
            if (static_cast<Atom>(e.xclient.data.l[0]) == g.wmDelete) handle(WM_CLOSE, 0, 0);
            break;
        default:
            break;
    }
}

struct WindowEvents {
    static void dispatch(Window* w, void* e) { w->onEvent(e); }
    static int everyRound(Window* w) { return w->everyRound(); }
    static bool wantsRawKeys(Window* w) { return w->wantsRawKeys(); }
};

std::string Window::textOf(void* raw) {
    if (!x_) return {};
    return input::writtenText(x_->ic, &static_cast<XEvent*>(raw)->xkey);
}

void* Window::xDisplay() const { return G().dpy; }

bool Window::heldNow(unsigned& buttons, float& x, float& y, char (&keys)[32]) const {
    ::Display* d = G().dpy;
    if (!d || !hwnd_) return false;
    ::Window root = 0, child = 0;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    if (!XQueryPointer(d, hwnd_, &root, &child, &rx, &ry, &wx, &wy, &mask)) return false;
    XQueryKeymap(d, keys);
    // whatever happened before these answers is waiting by now: it is handled first
    if (XEventsQueued(d, QueuedAlready) > 0) return false;
    buttons = mask;
    x = wx / dpiScale();
    y = wy / dpiScale();
    return true;
}

namespace {
std::atomic<bool> gRefused{false};
int noteRefusal(::Display*, XErrorEvent*) {
    gRefused = true;
    return 0;
}
}  // namespace

bool holdStopKey(bool wanted, std::function<void()> pressed) {
    Global& g = G();
    if (!g.dpy) return false;
    if (wanted) g.stopPressed = std::move(pressed);
    if (wanted == g.stopHeld) return g.stopHeld;
    const KeyCode code = XKeysymToKeycode(g.dpy, XK_End);
    if (!code) return false;
    // with Caps Lock or Num Lock on as well
    const unsigned extra[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
    if (wanted) {
        XSync(g.dpy, False);
        gRefused = false;
        auto* previous = XSetErrorHandler(noteRefusal);
        for (unsigned e : extra) XGrabKey(g.dpy, code, ControlMask | Mod1Mask | e, g.root, False, GrabModeAsync, GrabModeAsync);
        XSync(g.dpy, False);
        XSetErrorHandler(previous);
        g.stopHeld = !gRefused;
        if (!g.stopHeld) FD_WARN("Ctrl+Alt+End cannot be taken: another program holds it");
    } else {
        for (unsigned e : extra) XUngrabKey(g.dpy, code, ControlMask | Mod1Mask | e, g.root);
        g.stopHeld = false;
        g.stopPressed = {};
    }
    XFlush(g.dpy);
    return g.stopHeld;
}

bool stopKeyHeld() { return G().stopHeld; }

void wakeWindowEvents() {
    Global& g = G();
    if (g.wake[1] >= 0) {
        const char b = 1;
        (void)!::write(g.wake[1], &b, 1);
    }
}

bool processWindowEvents(int timeoutMs) {
    Global& g = G();
    if (!g.dpy) return false;
    // wake up for the next animation frame as well
    int wait = timeoutMs;
    for (auto& [_, w] : g.windows)
        if (w->animating()) wait = std::min(wait, 33);
    for (auto& [_, w] : g.windows)
        if (const int due = WindowEvents::everyRound(w); due >= 0) wait = std::min(wait, due);
    if (!XPending(g.dpy)) {
        pollfd p[2] = {{ConnectionNumber(g.dpy), POLLIN, 0}, {g.wake[0], POLLIN, 0}};
        ::poll(p, 2, std::max(0, wait));
        if (p[1].revents & POLLIN) {
            char drain[64];
            while (::read(g.wake[0], drain, sizeof drain) > 0) {
            }
        }
    }
    while (XPending(g.dpy)) {
        XEvent e;
        XNextEvent(g.dpy, &e);
        if (e.type == MappingNotify) {
            XRefreshKeyboardMapping(&e.xmapping);
            continue;
        }
        if (e.type == KeyPress && e.xkey.window == g.root && g.stopHeld && XLookupKeysym(&e.xkey, 0) == XK_End) {
            if (auto pressed = g.stopPressed) pressed();
            continue;
        }
        bool raw = false;
        if (e.type == KeyPress || e.type == KeyRelease)
            if (const auto it = g.windows.find(e.xany.window); it != g.windows.end()) raw = WindowEvents::wantsRawKeys(it->second);
        if (!raw && XFilterEvent(&e, None)) continue;
        auto it = g.windows.find(e.xany.window);
        if (it != g.windows.end()) WindowEvents::dispatch(it->second, &e);
    }
    // paint what needs it (a window may be gone after its own actions)
    const std::vector<unsigned long> ids = g.order;
    for (unsigned long id : ids) {
        auto it = g.windows.find(id);
        if (it != g.windows.end()) it->second->paintIfWanted();
    }
    return !g.windows.empty();
}

// ---- native dialogs: the file chooser of the desktop, if there is one

std::vector<std::wstring> pickFiles(HWND, bool folders, bool multiple) {
    std::vector<std::wstring> out;
    auto run = [&](const std::string& command) {
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) return false;
        std::string text;
        char buf[512];
        while (std::fgets(buf, sizeof buf, pipe)) text += buf;
        const int status = pclose(pipe);
        if (status != 0 && text.empty()) return false;
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            if (end > start) out.push_back(widen(std::string_view(text).substr(start, end - start)));
            start = end + 1;
        }
        return true;
    };
    const std::string zenity = std::string("zenity --file-selection") + (folders ? " --directory" : "") +
                               (multiple ? " --multiple --separator='\n'" : "") + " 2>/dev/null";
    if (std::system("command -v zenity >/dev/null 2>&1") == 0) {
        run(zenity);
    } else if (std::system("command -v kdialog >/dev/null 2>&1") == 0) {
        run(std::string("kdialog ") + (folders ? "--getexistingdirectory" : multiple ? "--getopenfilename --multiple --separate-output" : "--getopenfilename") + " 2>/dev/null");
    }
    return out;
}

}  // namespace fd::ui
