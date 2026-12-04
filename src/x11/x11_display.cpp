#include "wayland/wayland_display.h"
#include "x11/x11_display.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "core/log.h"

namespace fd::x11 {
namespace {

::Display* dpy(void* p) { return static_cast<::Display*>(p); }

int ignoreErrors(::Display*, XErrorEvent*) { return 0; }

// What the X server refuses (a window gone meanwhile, a request the desktop was not ready for) is noted
// and the program goes on: left to itself, Xlib would end the program from wherever it stood.
int noteError(::Display* d, XErrorEvent* e) {
    static std::atomic<int> noted{0};
    if (++noted <= 30) {
        char text[128] = {};
        XGetErrorText(d, e->error_code, text, sizeof text);
        FD_WARN("the X server refused a request: {} (request {}.{})", text, static_cast<int>(e->request_code),
                static_cast<int>(e->minor_code));
    }
    return 0;
}

// One connection per process may ask Xlib to make it safe for several threads, and it must be
// asked before any other call. The handler of errors is set with it, for every connection.
void initThreadsOnce() {
    static const Status ok = [] {
        const Status status = XInitThreads();
        XSetErrorHandler(noteError);
        return status;
    }();
    (void)ok;
}

// Windows' notion of a wheel notch is 120.
constexpr int kNotch = 120;

}  // namespace

void initThreads() { initThreadsOnce(); }

bool underWayland() {
    static const bool answer = [] {
        initThreadsOnce();
        ::Display* d = XOpenDisplay(nullptr);
        if (!d) return false;
        int opcode = 0, event = 0, error = 0;
        bool found = XQueryExtension(d, "XWAYLAND", &opcode, &event, &error) == True;
        // older XWayland servers do not name the extension, but name their outputs
        if (!found && XQueryExtension(d, "RANDR", &opcode, &event, &error)) {
            int count = 0;
            if (XRRMonitorInfo* list = XRRGetMonitors(d, DefaultRootWindow(d), True, &count)) {
                for (int i = 0; i < count && !found; ++i)
                    if (char* name = XGetAtomName(d, list[i].name)) {
                        found = std::strncmp(name, "XWAYLAND", 8) == 0;
                        XFree(name);
                    }
                XRRFreeMonitors(list);
            }
        }
        XCloseDisplay(d);
        return found;
    }();
    return answer;
}

struct Display::Shm {
    XShmSegmentInfo info{};
    XImage* image = nullptr;
    int width = 0, height = 0;
    ~Shm() = default;
};

std::unique_ptr<Display> Display::open(const char* name) {
    initThreadsOnce();
    if (!name && wayland::wanted())
        if (auto compositor = wayland::openDisplay()) return compositor;
    std::unique_ptr<Display> d(new Display());
    if (!d->setup(name)) return nullptr;
    return d;
}

bool Display::setup(const char* name) {
    ::Display* x = XOpenDisplay(name);
    if (!x) return false;
    display_ = x;
    screen_ = DefaultScreen(x);
    root_ = RootWindow(x, screen_);
    screenW_ = DisplayWidth(x, screen_);
    screenH_ = DisplayHeight(x, screen_);
    depth_ = DefaultDepth(x, screen_);
    int event = 0, error = 0, major = 0, minor = 0;
    if (!XTestQueryExtension(x, &event, &error, &major, &minor)) {
        FD_ERROR("the X server has no XTest: remote input cannot be applied");
        return false;
    }
    if (!XFixesQueryExtension(x, &event, &error)) {
        FD_ERROR("the X server has no XFixes: the pointer cannot be captured");
        return false;
    }
    shm_ = XShmQueryExtension(x) != 0;
    randr_ = XRRQueryExtension(x, &event, &error) != 0;
    XDisplayKeycodes(x, &minKeycode_, &maxKeycode_);
    return true;
}

Display::Display() = default;

Display::~Display() {
    if (!display_) return;  // a screen reached another way: it looked after itself
    releaseAll();
    if (image_ && image_->image) {
        XShmDetach(dpy(display_), &image_->info);
        XDestroyImage(image_->image);
        shmdt(image_->info.shmaddr);
        shmctl(image_->info.shmid, IPC_RMID, nullptr);
    }
    if (display_) XCloseDisplay(dpy(display_));
}

void Display::flush() { XFlush(dpy(display_)); }

std::vector<Monitor> Display::monitors() {
    std::lock_guard lock(mutex_);
    std::vector<Monitor> out;
    if (randr_) {
        if (XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy(display_), root_)) {
            const RROutput primary = XRRGetOutputPrimary(dpy(display_), root_);
            for (int i = 0; i < res->noutput; ++i) {
                XRROutputInfo* info = XRRGetOutputInfo(dpy(display_), res, res->outputs[i]);
                if (info && info->connection == RR_Connected && info->crtc) {
                    if (XRRCrtcInfo* crtc = XRRGetCrtcInfo(dpy(display_), res, info->crtc)) {
                        if (crtc->width > 0 && crtc->height > 0) {
                            Monitor m;
                            m.name = info->name ? std::string(info->name, static_cast<size_t>(info->nameLen)) : "screen";
                            m.x = crtc->x;
                            m.y = crtc->y;
                            m.width = static_cast<int>(crtc->width);
                            m.height = static_cast<int>(crtc->height);
                            m.primary = res->outputs[i] == primary;
                            out.push_back(std::move(m));
                        }
                        XRRFreeCrtcInfo(crtc);
                    }
                }
                if (info) XRRFreeOutputInfo(info);
            }
            XRRFreeScreenResources(res);
        }
    }
    if (out.empty()) {
        Monitor m;
        m.name = "screen";
        m.width = screenW_;
        m.height = screenH_;
        m.primary = true;
        out.push_back(m);
    }
    // the primary first, then left to right
    std::stable_sort(out.begin(), out.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary) return a.primary;
        return a.x < b.x;
    });
    if (std::none_of(out.begin(), out.end(), [](const Monitor& m) { return m.primary; })) out[0].primary = true;
    for (size_t i = 0; i < out.size(); ++i) out[i].index = static_cast<int>(i);
    return out;
}

bool Display::capture(const Monitor& m, video::Image& out) {
    std::lock_guard lock(mutex_);
    ::Display* x = dpy(display_);
    if (m.width <= 0 || m.height <= 0) return false;
    if (out.width != m.width || out.height != m.height || out.plane[0].empty()) out = video::makeBgra(m.width, m.height);
    // an error of the X server (a window that goes away while it is read) must not end the program
    auto* previous = XSetErrorHandler(ignoreErrors);
    bool ok = false;
    XImage* picture = nullptr;
    if (shm_) {
        if (!image_ || !image_->image || image_->width != m.width || image_->height != m.height) {
            if (image_ && image_->image) {
                XShmDetach(x, &image_->info);
                XDestroyImage(image_->image);
                shmdt(image_->info.shmaddr);
                shmctl(image_->info.shmid, IPC_RMID, nullptr);
            }
            image_ = std::make_unique<Shm>();
            image_->image = XShmCreateImage(x, DefaultVisual(x, screen_), static_cast<unsigned>(depth_), ZPixmap, nullptr,
                                            &image_->info, static_cast<unsigned>(m.width), static_cast<unsigned>(m.height));
            if (image_->image) {
                image_->info.shmid = shmget(IPC_PRIVATE, static_cast<size_t>(image_->image->bytes_per_line) * m.height,
                                            IPC_CREAT | 0600);
                image_->info.shmaddr = image_->image->data =
                    image_->info.shmid >= 0 ? static_cast<char*>(shmat(image_->info.shmid, nullptr, 0)) : nullptr;
                image_->info.readOnly = False;
                if (image_->info.shmid < 0 || image_->info.shmaddr == reinterpret_cast<char*>(-1) ||
                    !XShmAttach(x, &image_->info)) {
                    if (image_->info.shmid >= 0) shmctl(image_->info.shmid, IPC_RMID, nullptr);
                    XDestroyImage(image_->image);
                    image_->image = nullptr;
                    shm_ = false;  // for good: no shared memory with this server
                } else {
                    XSync(x, False);
                    shmctl(image_->info.shmid, IPC_RMID, nullptr);  // goes away with its last user
                    image_->width = m.width;
                    image_->height = m.height;
                }
            }
        }
        if (shm_ && image_ && image_->image && XShmGetImage(x, root_, image_->image, m.x, m.y, AllPlanes)) picture = image_->image;
    }
    XImage* owned = nullptr;
    if (!picture) {
        owned = XGetImage(x, root_, m.x, m.y, static_cast<unsigned>(m.width), static_cast<unsigned>(m.height), AllPlanes, ZPixmap);
        picture = owned;
    }
    if (picture && picture->bits_per_pixel == 32 && picture->red_mask == 0xFF0000 && picture->green_mask == 0xFF00 &&
        picture->blue_mask == 0xFF) {
        // 0x00RRGGBB in a little endian word is B, G, R, X in memory: the BGRA of the rest of the program
        for (int row = 0; row < m.height; ++row) {
            const auto* src = reinterpret_cast<const uint8_t*>(picture->data) + static_cast<size_t>(row) * picture->bytes_per_line;
            uint8_t* dst = out.plane[0].data() + static_cast<size_t>(row) * out.stride[0];
            std::memcpy(dst, src, static_cast<size_t>(m.width) * 4);
            for (int col = 0; col < m.width; ++col) dst[col * 4 + 3] = 255;
        }
        ok = true;
    } else if (picture) {
        FD_WARN("the X screen is not 32 bits per pixel with the usual colour masks ({} bits): it cannot be captured",
                picture->bits_per_pixel);
    }
    if (owned) XDestroyImage(owned);
    XSetErrorHandler(previous);
    return ok;
}

bool Display::cursor(CursorImage& out) {
    std::lock_guard lock(mutex_);
    XFixesCursorImage* c = XFixesGetCursorImage(dpy(display_));
    if (!c) return false;
    out.visible = true;
    out.x = c->x;
    out.y = c->y;
    out.hotX = c->xhot;
    out.hotY = c->yhot;
    out.serial = c->cursor_serial;
    out.width = c->width;
    out.height = c->height;
    out.pixels.resize(static_cast<size_t>(c->width) * c->height * 4);
    for (int i = 0; i < c->width * c->height; ++i) {
        const uint32_t argb = static_cast<uint32_t>(c->pixels[i]);  // premultiplied
        const uint32_t a = argb >> 24;
        uint8_t* p = &out.pixels[static_cast<size_t>(i) * 4];
        // straight alpha, as the rest of the program has it
        auto straight = [a](uint32_t v) { return static_cast<uint8_t>(a ? std::min<uint32_t>(255, v * 255 / a) : 0); };
        p[0] = straight(argb & 0xFF);
        p[1] = straight((argb >> 8) & 0xFF);
        p[2] = straight((argb >> 16) & 0xFF);
        p[3] = static_cast<uint8_t>(a);
    }
    XFree(c);
    return true;
}

void Display::movePointer(int x, int y) {
    std::lock_guard lock(mutex_);
    XTestFakeMotionEvent(dpy(display_), screen_, x, y, 0);
    flush();
}

void Display::button(int index, bool down) {
    static constexpr int kX[] = {1, 3, 2, 8, 9};
    if (index < 0 || index > 4) return;
    std::lock_guard lock(mutex_);
    const int number = kX[index];
    if (down)
        buttons_ |= 1u << number;
    else
        buttons_ &= ~(1u << number);
    XTestFakeButtonEvent(dpy(display_), static_cast<unsigned>(number), down ? True : False, 0);
    flush();
}

void Display::wheel(int delta, bool horizontal) {
    std::lock_guard lock(mutex_);
    int notches = delta / kNotch;
    if (notches == 0) notches = delta > 0 ? 1 : delta < 0 ? -1 : 0;
    if (notches > 20) notches = 20;
    if (notches < -20) notches = -20;
    // 4 up, 5 down, 6 left, 7 right
    const unsigned button = horizontal ? (notches > 0 ? 7u : 6u) : (notches > 0 ? 4u : 5u);
    for (int i = 0; i < std::abs(notches); ++i) {
        XTestFakeButtonEvent(dpy(display_), button, True, 0);
        XTestFakeButtonEvent(dpy(display_), button, False, 0);
    }
    flush();
}

void Display::key(int evdev, bool down) {
    const int keycode = evdev + 8;  // X numbers the kernel's keys from 8
    if (keycode < minKeycode_ || keycode > maxKeycode_) return;
    std::lock_guard lock(mutex_);
    if (down)
        keys_.insert(evdev);
    else
        keys_.erase(evdev);
    XTestFakeKeyEvent(dpy(display_), static_cast<unsigned>(keycode), down ? True : False, 0);
    flush();
}

namespace {

// What a key writes by itself in a layout (the group of XKB)
KeySym symbolAlone(XkbDescPtr keyboard, int code, int group) {
    const int groups = XkbKeyNumGroups(keyboard, code);
    if (!groups) return NoSymbol;
    return XkbKeySymEntry(keyboard, code, 0, group < groups ? group : 0);
}

}  // namespace

int Display::keyWriting(unsigned long symbol) {
    std::lock_guard lock(mutex_);
    ::Display* x = dpy(display_);
    XkbStateRec state{};
    if (XkbGetState(x, XkbUseCoreKbd, &state) != Success) return 0;
    // asked anew every time: the layouts may have changed
    XkbDescPtr keyboard = XkbGetMap(x, XkbAllClientInfoMask, XkbUseCoreKbd);
    if (!keyboard) return 0;
    int found = 0;
    for (int turn = -1; turn < XkbNumKbdGroups && !found; ++turn) {
        const int group = turn < 0 ? state.group : turn;
        for (int code = keyboard->min_key_code; code <= keyboard->max_key_code && !found; ++code)
            if (std::none_of(lent_.begin(), lent_.end(), [code](const Lent& l) { return l.keycode == code; }) &&
                symbolAlone(keyboard, code, group) == symbol)
                found = code - 8;
    }
    XkbFreeClientMap(keyboard, 0, True);
    return found;
}

void Display::typeCharacter(char32_t character) {
    if (character < 32 || character == 127 || character > 0x10FFFF) return;
    std::lock_guard lock(mutex_);
    ::Display* x = dpy(display_);
    const KeySym sym = character == 0x20AC ? XK_EuroSign
                       : character < 0x100 ? static_cast<KeySym>(character)
                                           : static_cast<KeySym>(0x01000000u + character);
    // the character is given as it is: Caps Lock here would turn it into another
    XkbStateRec state{};
    const bool caps = XkbGetState(x, XkbUseCoreKbd, &state) == Success && (state.locked_mods & LockMask);
    if (caps) XkbLockModifiers(x, XkbUseCoreKbd, LockMask, 0);
    if (!typeOnOwnKey(sym)) typeOnLentKey(sym);
    if (caps) XkbLockModifiers(x, XkbUseCoreKbd, LockMask, LockMask);
    XFlush(x);
}

// With mutex_ held. A character that a key of the layout in use writes is typed on that key, with the
// modifiers it takes: no key has to be lent, and no program has to learn a new keyboard map.
bool Display::typeOnOwnKey(unsigned long symbol) {
    ::Display* x = dpy(display_);
    XkbStateRec state{};
    if (XkbGetState(x, XkbUseCoreKbd, &state) != Success) return false;
    XkbDescPtr keyboard = XkbGetMap(x, XkbAllClientInfoMask, XkbUseCoreKbd);
    if (!keyboard) return false;
    int shiftKey = 0, thirdKey = 0;  // Shift, and the key of the third level (AltGr)
    for (int code = keyboard->min_key_code; code <= keyboard->max_key_code; ++code) {
        const KeySym s = symbolAlone(keyboard, code, state.group);
        if (s == XK_Shift_L && !shiftKey) shiftKey = code;
        if (s == XK_ISO_Level3_Shift && !thirdKey && keyboard->map->modmap && keyboard->map->modmap[code]) thirdKey = code;
    }
    const unsigned third = thirdKey ? keyboard->map->modmap[thirdKey] : 0;
    int found = 0;
    unsigned needed = 0;
    for (const unsigned mods : {0u, unsigned(ShiftMask), third, unsigned(ShiftMask) | third}) {
        if (!third && mods > ShiftMask) break;
        for (int code = keyboard->min_key_code; code <= keyboard->max_key_code && !found; ++code) {
            if (keys_.contains(code - 8) || std::any_of(lent_.begin(), lent_.end(), [code](const Lent& l) { return l.keycode == code; }))
                continue;
            unsigned used = 0;
            KeySym out = NoSymbol;
            if (XkbTranslateKeyCode(keyboard, static_cast<KeyCode>(code), XkbBuildCoreState(mods, state.group), &used, &out) &&
                out == symbol) {
                found = code;
                needed = mods;
            }
        }
        if (found) break;
    }
    // the modifiers held for the remote side, brought to those this character takes for the time of the key
    std::vector<std::pair<int, bool>> turned;  // keycode, and whether it was pressed for this
    auto bring = [&](unsigned mask, int pressWith) {
        std::vector<int> ours;
        for (const int evdev : keys_) {
            const int code = evdev + 8;
            if (code <= keyboard->max_key_code && keyboard->map->modmap && (keyboard->map->modmap[code] & mask)) ours.push_back(code);
        }
        if (needed & mask) {
            if (!(state.mods & mask) && pressWith) turned.emplace_back(pressWith, true);
        } else if (state.mods & mask) {
            if (ours.empty()) return false;  // held by the person here: not for this program to let go
            for (const int code : ours) turned.emplace_back(code, false);
        }
        return true;
    };
    const bool can = found && bring(ShiftMask, shiftKey) && (!third || bring(third, thirdKey));
    XkbFreeClientMap(keyboard, 0, True);
    if (!can) return false;
    for (const auto& [code, press] : turned) XTestFakeKeyEvent(x, static_cast<unsigned>(code), press ? True : False, 0);
    XTestFakeKeyEvent(x, static_cast<unsigned>(found), True, 0);
    XTestFakeKeyEvent(x, static_cast<unsigned>(found), False, 0);
    for (auto it = turned.rbegin(); it != turned.rend(); ++it)
        XTestFakeKeyEvent(x, static_cast<unsigned>(it->first), it->second ? False : True, 0);
    return true;
}

// With mutex_ held.
bool Display::typeOnLentKey(unsigned long sym) {
    ::Display* x = dpy(display_);
    int keycode = 0;
    for (Lent& l : lent_)
        if (l.symbol == sym) {
            keycode = l.keycode;
            l.used = ++useCounter_;
        }
    if (!keycode) {
        constexpr size_t kMaxLent = 8;
        if (lent_.size() >= kMaxLent) {
            // the key used longest ago is lent for this character instead
            auto oldest = std::min_element(lent_.begin(), lent_.end(), [](const Lent& a, const Lent& b) { return a.used < b.used; });
            keycode = oldest->keycode;
            lent_.erase(oldest);
        } else {
            int perKey = 0;
            KeySym* map = XGetKeyboardMapping(x, static_cast<KeyCode>(minKeycode_), maxKeycode_ - minKeycode_ + 1, &perKey);
            if (!map || perKey < 1) {
                if (map) XFree(map);
                return false;
            }
            for (int code = maxKeycode_; code >= minKeycode_ && !keycode; --code) {
                bool empty = true;
                for (int k = 0; k < perKey; ++k)
                    if (map[(code - minKeycode_) * perKey + k] != NoSymbol) empty = false;
                for (const Lent& l : lent_)
                    if (l.keycode == code) empty = false;
                if (empty) keycode = code;
            }
            XFree(map);
        }
        if (!keycode) return false;  // no key to lend
        // the same with Shift: a letter alone would be given a lower and an upper case by the server
        KeySym lent[2] = {sym, sym};
        XChangeKeyboardMapping(x, keycode, 2, lent, 1);
        XSync(x, False);  // every program has been told before the key arrives
        lent_.push_back({keycode, sym, ++useCounter_});
    }
    XTestFakeKeyEvent(x, static_cast<unsigned>(keycode), True, 0);
    XTestFakeKeyEvent(x, static_cast<unsigned>(keycode), False, 0);
    return true;
}

// With mutex_ held.
void Display::giveBackLent() {
    if (lent_.empty()) return;
    ::Display* x = dpy(display_);
    KeySym none[1] = {NoSymbol};
    for (const Lent& l : lent_) XChangeKeyboardMapping(x, l.keycode, 1, none, 1);
    lent_.clear();
    XFlush(x);
}

void Display::releaseButtons() {
    std::lock_guard lock(mutex_);
    for (int n = 1; n < 32; ++n)
        if (buttons_ & (1u << n)) XTestFakeButtonEvent(dpy(display_), static_cast<unsigned>(n), False, 0);
    buttons_ = 0;
    flush();
}

void Display::releaseAll() {
    if (!display_) return;
    std::lock_guard lock(mutex_);
    for (int evdev : keys_) XTestFakeKeyEvent(dpy(display_), static_cast<unsigned>(evdev + 8), False, 0);
    keys_.clear();
    for (int n = 1; n < 32; ++n)
        if (buttons_ & (1u << n)) XTestFakeButtonEvent(dpy(display_), static_cast<unsigned>(n), False, 0);
    buttons_ = 0;
    giveBackLent();
    flush();
}

bool Display::buttonsHeld() const {
    std::lock_guard lock(mutex_);
    return buttons_ != 0;
}

}  // namespace fd::x11
