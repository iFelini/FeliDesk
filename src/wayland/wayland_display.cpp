#include "wayland/wayland_display.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/log.h"

namespace fd::wayland {
namespace {
std::atomic<uint64_t> gInjectedAt{0};
}

uint64_t lastInjectedMs() { return gInjectedAt; }

bool wanted() {
    static const bool answer = [] {
        const char* chosen = std::getenv("FELIDESK_BACKEND");
        if (chosen && std::strcmp(chosen, "x11") == 0) return false;
        const char* socket = std::getenv("WAYLAND_DISPLAY");
        if (!socket || !*socket) return false;
        if (chosen && std::strcmp(chosen, "wayland") == 0) return true;
        // a plain X server beside a Wayland session (a virtual one, say) is reached the X way
        const char* x = std::getenv("DISPLAY");
        return !x || !*x || x11::underWayland();
    }();
    return answer;
}

}  // namespace fd::wayland

#ifdef FD_WITH_WAYLAND

#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "virtual-keyboard-unstable-v1-client.h"
#include "wlr-screencopy-unstable-v1-client.h"
#include "wlr-virtual-pointer-unstable-v1-client.h"

namespace fd::wayland {
namespace {

struct Output {
    wl_output* handle = nullptr;
    uint32_t id = 0;
    std::string name;
    int width = 0, height = 0;  // of the current mode, in pixels
    int transform = 0;
    zwlr_virtual_pointer_v1* pointer = nullptr;  // a mouse that moves over this output
};

// A connection to the compositor with what it offers
struct Compositor {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_shm* shm = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    zwlr_screencopy_manager_v1* screencopy = nullptr;
    zwlr_virtual_pointer_manager_v1* pointers = nullptr;
    zwp_virtual_keyboard_manager_v1* keyboards = nullptr;
    uint32_t screencopyVersion = 0, pointersVersion = 0;
    std::vector<std::unique_ptr<Output>> outputs;
    uint32_t capabilities = 0;  // what the seat has: asking for a keyboard it has not ends the connection
    std::string keymap;         // the one of the keyboard of this session

    ~Compositor() {
        for (auto& o : outputs) {
            if (o->pointer) zwlr_virtual_pointer_v1_destroy(o->pointer);
            wl_output_destroy(o->handle);
        }
        if (keyboard) wl_keyboard_destroy(keyboard);
        if (screencopy) zwlr_screencopy_manager_v1_destroy(screencopy);
        if (pointers) zwlr_virtual_pointer_manager_v1_destroy(pointers);
        if (keyboards) wl_proxy_destroy(reinterpret_cast<wl_proxy*>(keyboards));
        if (seat) wl_seat_destroy(seat);
        if (shm) wl_shm_destroy(shm);
        if (registry) wl_registry_destroy(registry);
        if (display) {
            wl_display_flush(display);
            wl_display_disconnect(display);
        }
    }

    // Lets events in until `done` says so or `ms` pass; false then, or if the connection is gone
    template <class F>
    bool wait(F&& done, int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (true) {
            if (wl_display_dispatch_pending(display) < 0) return false;
            if (done()) return true;
            while (wl_display_prepare_read(display) != 0)
                if (wl_display_dispatch_pending(display) < 0) return false;
            if (done()) {
                wl_display_cancel_read(display);
                return true;
            }
            wl_display_flush(display);
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            pollfd p{wl_display_get_fd(display), POLLIN, 0};
            if (left <= 0 || ::poll(&p, 1, static_cast<int>(left)) <= 0) {
                wl_display_cancel_read(display);
                if (left <= 0) return false;
                continue;
            }
            if (wl_display_read_events(display) < 0) return false;
        }
    }

    // Takes in what the compositor has said, without waiting: a program that never reads is cut off in the
    // end, and one that only sends would not know. False if the connection is gone.
    bool drain() {
        while (wl_display_prepare_read(display) != 0)
            if (wl_display_dispatch_pending(display) < 0) return false;
        pollfd p{wl_display_get_fd(display), POLLIN, 0};
        if (::poll(&p, 1, 0) > 0) {
            if (wl_display_read_events(display) < 0) return false;
        } else {
            wl_display_cancel_read(display);
        }
        return wl_display_dispatch_pending(display) >= 0;
    }

    // Every request sent before has been answered
    bool roundtrip(int ms = 3000) {
        bool answered = false;
        wl_callback* callback = wl_display_sync(display);
        static const wl_callback_listener listener = {[](void* d, wl_callback*, uint32_t) { *static_cast<bool*>(d) = true; }};
        wl_callback_add_listener(callback, &listener, &answered);
        const bool ok = wait([&] { return answered; }, ms);
        wl_callback_destroy(callback);
        return ok;
    }

    static void geometry(void* d, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t transform) {
        static_cast<Output*>(d)->transform = transform;
    }
    static void mode(void* d, wl_output*, uint32_t flags, int32_t width, int32_t height, int32_t) {
        if (!(flags & WL_OUTPUT_MODE_CURRENT)) return;
        auto* o = static_cast<Output*>(d);
        o->width = width;
        o->height = height;
    }
    static void done(void*, wl_output*) {}
    static void scale(void*, wl_output*, int32_t) {}
    static void name(void* d, wl_output*, const char* n) { static_cast<Output*>(d)->name = n; }
    static void description(void*, wl_output*, const char*) {}

    static void keymapEvent(void* d, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
        auto* self = static_cast<Compositor*>(d);
        if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 1 && size < (1u << 22)) {
            void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (map != MAP_FAILED) {
                // the keyboard this program makes shows up here too: only the first map is the session's own
                if (self->keymap.empty()) self->keymap.assign(static_cast<const char*>(map), ::strnlen(static_cast<const char*>(map), size));
                ::munmap(map, size);
            }
        }
        ::close(fd);
    }

    static void global(void* d, wl_registry* registry, uint32_t id, const char* interface, uint32_t version) {
        auto* self = static_cast<Compositor*>(d);
        const std::string i = interface;
        if (i == wl_shm_interface.name) {
            self->shm = static_cast<wl_shm*>(wl_registry_bind(registry, id, &wl_shm_interface, 1));
        } else if (i == wl_seat_interface.name && !self->seat) {
            self->seat = static_cast<wl_seat*>(wl_registry_bind(registry, id, &wl_seat_interface, std::min(version, 5u)));
            static const wl_seat_listener listener = {
                [](void* d2, wl_seat*, uint32_t capabilities) { static_cast<Compositor*>(d2)->capabilities = capabilities; },
                [](void*, wl_seat*, const char*) {}};
            wl_seat_add_listener(self->seat, &listener, self);
        } else if (i == wl_output_interface.name) {
            auto o = std::make_unique<Output>();
            o->id = id;
            o->handle = static_cast<wl_output*>(wl_registry_bind(registry, id, &wl_output_interface, std::min(version, 4u)));
            static const wl_output_listener listener = {geometry, mode, done, scale, name, description};
            wl_output_add_listener(o->handle, &listener, o.get());
            self->outputs.push_back(std::move(o));
        } else if (i == zwlr_screencopy_manager_v1_interface.name) {
            self->screencopyVersion = std::min(version, 3u);
            self->screencopy = static_cast<zwlr_screencopy_manager_v1*>(
                wl_registry_bind(registry, id, &zwlr_screencopy_manager_v1_interface, self->screencopyVersion));
        } else if (i == zwlr_virtual_pointer_manager_v1_interface.name) {
            self->pointersVersion = std::min(version, 2u);
            self->pointers = static_cast<zwlr_virtual_pointer_manager_v1*>(
                wl_registry_bind(registry, id, &zwlr_virtual_pointer_manager_v1_interface, self->pointersVersion));
        } else if (i == zwp_virtual_keyboard_manager_v1_interface.name) {
            self->keyboards = static_cast<zwp_virtual_keyboard_manager_v1*>(
                wl_registry_bind(registry, id, &zwp_virtual_keyboard_manager_v1_interface, 1));
        }
    }
    static void globalRemove(void* d, wl_registry*, uint32_t id) {
        auto* self = static_cast<Compositor*>(d);
        for (auto it = self->outputs.begin(); it != self->outputs.end(); ++it)
            if ((*it)->id == id) {
                if ((*it)->pointer) zwlr_virtual_pointer_v1_destroy((*it)->pointer);
                wl_output_destroy((*it)->handle);
                self->outputs.erase(it);
                return;
            }
    }

    bool connect() {
        display = wl_display_connect(nullptr);
        if (!display) return false;
        registry = wl_display_get_registry(display);
        static const wl_registry_listener listener = {global, globalRemove};
        wl_registry_add_listener(registry, &listener, this);
        if (!roundtrip() || !roundtrip()) return false;  // the globals, then what they say of themselves
        return true;
    }

    bool complete() const { return shm && seat && screencopy && pointers && keyboards && !outputs.empty(); }

    std::string missing() const {
        std::string out;
        if (!screencopy) out += " wlr-screencopy";
        if (!pointers) out += " wlr-virtual-pointer";
        if (!keyboards) out += " virtual-keyboard";
        if (outputs.empty()) out += " (no output)";
        return out;
    }

    // The keyboard map of the session, as the compositor tells it to every program with a keyboard
    void learnKeymap() {
        if (!seat || keyboard || !(capabilities & WL_SEAT_CAPABILITY_KEYBOARD)) return;
        keyboard = wl_seat_get_keyboard(seat);
        static const wl_keyboard_listener listener = {
            keymapEvent,
            [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {},
            [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
            [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t) {},
            [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
            [](void*, wl_keyboard*, int32_t, int32_t) {},
        };
        wl_keyboard_add_listener(keyboard, &listener, this);
        roundtrip();
    }
};

// A file in memory with this content, for the compositor to read
int memoryFile(const char* label, size_t size) {
    const int fd = ::memfd_create(label, MFD_CLOEXEC);
    if (fd >= 0 && ::ftruncate(fd, static_cast<off_t>(size)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// The picture of the arrow shown to who watches where the remote side last put the pointer: the pointer of
// the session itself is already in the picture of the screen, and its shape cannot be asked
x11::CursorImage arrow() {
    static const char* rows[] = {
        "X               ", "XX              ", "X.X             ", "X..X            ", "X...X           ", "X....X          ",
        "X.....X         ", "X......X        ", "X.......X       ", "X........X      ", "X.....XXXXX     ", "X..X..X         ",
        "X.X X..X        ", "XX  X..X        ", "X    X..X       ", "     X..X       ", "      XX        ",
    };
    x11::CursorImage c;
    c.width = 16;
    c.height = static_cast<int>(std::size(rows));
    c.pixels.assign(static_cast<size_t>(c.width) * c.height * 4, 0);
    for (int y = 0; y < c.height; ++y)
        for (int x = 0; x < c.width; ++x) {
            const char p = rows[y][x];
            if (p == ' ') continue;
            const uint8_t v = p == 'X' ? 0 : 255;
            uint8_t* out = &c.pixels[(static_cast<size_t>(y) * c.width + x) * 4];
            out[0] = out[1] = out[2] = v;
            out[3] = 255;
        }
    c.serial = 1;
    return c;
}

class WaylandDisplay : public x11::Display {
public:
    bool setup() {
        if (!c_.connect()) return false;
        if (!c_.complete()) {
            FD_WARN("this Wayland compositor does not offer:{}", c_.missing());
            return false;
        }
        c_.learnKeymap();
        context_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (!context_) return false;
        if (c_.keymap.empty()) {  // the session told none: the usual one, as the environment sets it
            if (xkb_keymap* fallback = xkb_keymap_new_from_names(context_, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS)) {
                if (char* text = xkb_keymap_get_as_string(fallback, XKB_KEYMAP_FORMAT_TEXT_V1)) {
                    c_.keymap = text;
                    std::free(text);
                }
                xkb_keymap_unref(fallback);
            }
        }
        map_ = xkb_keymap_new_from_string(context_, c_.keymap.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!map_) return false;
        state_ = xkb_state_new(map_);
        virtualKeyboard_ = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(c_.keyboards, c_.seat);
        sendKeymap(c_.keymap);
        return c_.roundtrip();
    }

    ~WaylandDisplay() override {
        releaseAll();
        dropBuffer();
        if (virtualKeyboard_) zwp_virtual_keyboard_v1_destroy(virtualKeyboard_);
        if (state_) xkb_state_unref(state_);
        if (map_) xkb_keymap_unref(map_);
        if (context_) xkb_context_unref(context_);
    }

    const char* captureName() const override { return "Wayland"; }

    // The outputs side by side, each at its size in pixels: where they are in the desktop does not matter, every
    // output has a mouse of its own
    std::vector<x11::Monitor> monitors() override {
        std::lock_guard lock(lock_);
        c_.roundtrip(500);
        return list();
    }

    int screenWidth() const override {
        std::lock_guard lock(lock_);
        int w = 0;
        for (const auto& m : list()) w += m.width;
        return w;
    }
    int screenHeight() const override {
        std::lock_guard lock(lock_);
        int h = 0;
        for (const auto& m : list()) h = std::max(h, m.height);
        return h;
    }

    bool capture(const x11::Monitor& m, video::Image& out) override {
        std::lock_guard lock(lock_);
        Output* output = nullptr;
        for (auto& o : c_.outputs)
            if (o->name == m.name) output = o.get();
        if (!output && m.index >= 0 && m.index < static_cast<int>(c_.outputs.size())) output = c_.outputs[m.index].get();
        if (!output) return false;
        Frame frame;
        frame.version = c_.screencopyVersion;
        // with the pointer drawn in the picture
        zwlr_screencopy_frame_v1* request = zwlr_screencopy_manager_v1_capture_output(c_.screencopy, 1, output->handle);
        static const zwlr_screencopy_frame_v1_listener listener = {
            [](void* d, zwlr_screencopy_frame_v1*, uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
                auto* f = static_cast<Frame*>(d);
                f->format = format;
                f->width = static_cast<int>(width);
                f->height = static_cast<int>(height);
                f->stride = static_cast<int>(stride);
                if (f->version < 3) f->described = true;
            },
            [](void* d, zwlr_screencopy_frame_v1*, uint32_t flags) {
                static_cast<Frame*>(d)->upsideDown = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
            },
            [](void* d, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t) { static_cast<Frame*>(d)->ready = true; },
            [](void* d, zwlr_screencopy_frame_v1*) { static_cast<Frame*>(d)->failed = true; },
            [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t, uint32_t) {},  // damage
            [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t) {},            // dmabuf
            [](void* d, zwlr_screencopy_frame_v1*) { static_cast<Frame*>(d)->described = true; },
        };
        zwlr_screencopy_frame_v1_add_listener(request, &listener, &frame);
        bool ok = c_.wait([&] { return frame.described || frame.failed; }, 1500) && !frame.failed;
        if (ok) ok = prepare(frame);
        if (ok) {
            zwlr_screencopy_frame_v1_copy(request, buffer_);
            ok = c_.wait([&] { return frame.ready || frame.failed; }, 1500) && frame.ready;
        }
        zwlr_screencopy_frame_v1_destroy(request);
        wl_display_flush(c_.display);
        // the compositor gives the picture as the panel is mounted: a turned screen is stood up here
        if (ok && !output->transform) ok = convert(frame, out);
        else if (ok && (ok = convert(frame, panel_))) video::uprightBgra(panel_, output->transform, out);
        if (!ok) dropBuffer();
        return ok;
    }

    bool cursor(x11::CursorImage& out) override {
        std::lock_guard lock(lock_);
        out = arrow();
        out.visible = placed_;
        out.x = placed_ ? x_ : -1;
        out.y = placed_ ? y_ : -1;
        return true;
    }

    void movePointer(int x, int y) override {
        std::lock_guard lock(lock_);
        const auto all = list();
        if (all.empty()) return;
        size_t at = 0;
        for (size_t i = 0; i < all.size(); ++i)
            if (x >= all[i].x && x < all[i].x + all[i].width) at = i;
        const x11::Monitor& m = all[at];
        Output& o = *c_.outputs[at];
        current_ = at;
        x_ = std::clamp(x, m.x, m.x + m.width - 1);
        y_ = std::clamp(y, m.y, m.y + m.height - 1);
        placed_ = true;
        injected();
        zwlr_virtual_pointer_v1* p = pointer(o);
        // a mouse of one output is told places of its panel: the compositor turns them as it turns the picture
        int px = 0, py = 0;
        video::panelPlace(o.transform, o.width, o.height, x_ - m.x, y_ - m.y, px, py);
        zwlr_virtual_pointer_v1_motion_absolute(p, time(), static_cast<uint32_t>(px), static_cast<uint32_t>(py),
                                                static_cast<uint32_t>(o.width), static_cast<uint32_t>(o.height));
        zwlr_virtual_pointer_v1_frame(p);
        deliver();
    }

    void button(int index, bool down) override {
        std::lock_guard lock(lock_);
        sendButton(index, down);
        deliver();
    }

    bool lost() const override {
        std::lock_guard lock(lock_);
        return lost_ || !c_.display || wl_display_get_error(c_.display) != 0;
    }

    void wheel(int delta, bool horizontal) override {
        std::lock_guard lock(lock_);
        zwlr_virtual_pointer_v1* p = currentPointer();
        if (!p || !delta) return;
        injected();
        const uint32_t axis = horizontal ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL;
        // Windows counts up and right as positive, 120 a notch; Wayland counts down as positive, about 15 a notch
        const double turned = (horizontal ? delta : -delta) / 120.0;
        zwlr_virtual_pointer_v1_axis_source(p, WL_POINTER_AXIS_SOURCE_WHEEL);
        if (std::abs(delta) >= 120)
            zwlr_virtual_pointer_v1_axis_discrete(p, time(), axis, wl_fixed_from_double(turned * 15), static_cast<int32_t>(turned));
        else
            zwlr_virtual_pointer_v1_axis(p, time(), axis, wl_fixed_from_double(turned * 15));
        zwlr_virtual_pointer_v1_frame(p);
        deliver();
    }

    void key(int evdev, bool down) override {
        std::lock_guard lock(lock_);
        if (evdev <= 0 || evdev + 8 > static_cast<int>(xkb_keymap_max_keycode(map_))) return;
        // A viewer tells a held key again and again; the programs here repeat it by themselves, and told
        // twice it would count twice in the state of Shift and the others, and never end there.
        if (down ? !keys_.insert(evdev).second : !keys_.erase(evdev)) return;
        sendKey(evdev, down);
        deliver();
    }

    int keyWriting(unsigned long symbol) override {
        std::lock_guard lock(lock_);
        const xkb_layout_index_t layouts = xkb_keymap_num_layouts(map_);
        const xkb_layout_index_t now = xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE);
        for (xkb_layout_index_t turn = 0; turn <= layouts; ++turn) {
            const xkb_layout_index_t layout = turn ? turn - 1 : now;  // the layout in use first
            for (xkb_keycode_t code = xkb_keymap_min_keycode(map_); code <= lastKey(); ++code) {
                const xkb_keysym_t* symbols = nullptr;
                if (xkb_keymap_key_get_syms_by_level(map_, code, layout, 0, &symbols) == 1 && symbols[0] == symbol)
                    return static_cast<int>(code) - 8;
            }
        }
        return 0;
    }

    // A character whatever the layout: on its own key of the session's map when it has one, else for a
    // moment the keyboard of this program has a map with that one key
    void typeCharacter(char32_t character) override {
        std::lock_guard lock(lock_);
        const xkb_keysym_t symbol = character == U'\n' || character == U'\r' ? XKB_KEY_Return
                                    : character == U'\t'                    ? XKB_KEY_Tab
                                    : character == 0x20AC                   ? XKB_KEY_EuroSign
                                                                            : xkb_utf32_to_keysym(static_cast<uint32_t>(character));
        if (symbol == XKB_KEY_NoSymbol) return;
        if (typeOnOwnKey(symbol)) return;
        char name[64] = {};
        if (xkb_keysym_get_name(symbol, name, sizeof name) <= 0) return;
        const std::string one = "xkb_keymap {\n"
                                "xkb_keycodes \"felidesk\" { minimum = 8; maximum = 255; <I9> = 9; };\n"
                                "xkb_types \"felidesk\" { include \"complete\" };\n"
                                "xkb_compatibility \"felidesk\" { include \"complete\" };\n"
                                "xkb_symbols \"felidesk\" { key <I9> { [ " +
                                std::string(name) + " ] }; };\n};\n";
        injected();
        sendKeymap(one);
        zwp_virtual_keyboard_v1_modifiers(virtualKeyboard_, 0, 0, 0, 0);
        zwp_virtual_keyboard_v1_key(virtualKeyboard_, time(), 1, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_key(virtualKeyboard_, time(), 1, WL_KEYBOARD_KEY_STATE_RELEASED);
        sendKeymap(c_.keymap);
        sendModifiers();
        deliver();
    }

    void releaseButtons() override {
        std::lock_guard lock(lock_);
        const auto held = buttons_;
        for (const auto& [index, _] : held) sendButton(index, false);
        if (c_.display) deliver();
    }

    bool buttonsHeld() const override {
        std::lock_guard lock(lock_);
        return !buttons_.empty();
    }

    void releaseAll() override {
        releaseButtons();
        std::lock_guard lock(lock_);
        if (!virtualKeyboard_ || !state_) return;
        const std::set<int> held = keys_;
        keys_.clear();
        for (int k : held) sendKey(k, false);
        // nothing is held now, whatever the count of the keys says; what is locked (Caps Lock) stays
        const xkb_mod_mask_t locked = xkb_state_serialize_mods(state_, XKB_STATE_MODS_LOCKED);
        const xkb_layout_index_t layout = xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_LOCKED);
        xkb_state_unref(state_);
        state_ = xkb_state_new(map_);
        xkb_state_update_mask(state_, 0, 0, locked, 0, 0, layout);
        sendModifiers();
        deliver();
    }

private:
    struct Frame {
        uint32_t version = 0, format = 0;
        int width = 0, height = 0, stride = 0;
        bool described = false, ready = false, failed = false, upsideDown = false;
    };

    static uint32_t time() { return static_cast<uint32_t>(steadyMs()); }
    static void injected() { gInjectedAt = steadyMs(); }

    std::vector<x11::Monitor> list() const {
        std::vector<x11::Monitor> out;
        int x = 0;
        for (size_t i = 0; i < c_.outputs.size(); ++i) {
            const Output& o = *c_.outputs[i];
            x11::Monitor m;
            m.index = static_cast<int>(i);
            m.name = o.name.empty() ? "wayland-" + std::to_string(i) : o.name;
            const bool turned = o.transform % 2 == 1;  // a quarter turn: the picture is as high as the mode is wide
            m.width = turned ? o.height : o.width;
            m.height = turned ? o.width : o.height;
            m.x = x;
            m.primary = i == 0;
            x += m.width;
            out.push_back(std::move(m));
        }
        return out;
    }

    bool prepare(const Frame& f) {
        if (f.width <= 0 || f.height <= 0 || f.width > 16384 || f.height > 16384 || f.stride < f.width * 4) return false;
        if (buffer_ && f.width == bufferW_ && f.height == bufferH_ && f.stride == bufferStride_ && f.format == bufferFormat_) return true;
        dropBuffer();
        bufferSize_ = static_cast<size_t>(f.stride) * f.height;
        const int fd = memoryFile("felidesk-screen", bufferSize_);
        if (fd < 0) return false;
        void* map = ::mmap(nullptr, bufferSize_, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            ::close(fd);
            return false;
        }
        pixels_ = static_cast<uint8_t*>(map);
        wl_shm_pool* pool = wl_shm_create_pool(c_.shm, fd, static_cast<int32_t>(bufferSize_));
        buffer_ = wl_shm_pool_create_buffer(pool, 0, f.width, f.height, f.stride, f.format);
        wl_shm_pool_destroy(pool);
        ::close(fd);
        bufferW_ = f.width;
        bufferH_ = f.height;
        bufferStride_ = f.stride;
        bufferFormat_ = f.format;
        return buffer_ != nullptr;
    }

    void dropBuffer() {
        if (buffer_) wl_buffer_destroy(buffer_);
        if (pixels_) ::munmap(pixels_, bufferSize_);
        buffer_ = nullptr;
        pixels_ = nullptr;
    }

    // The picture as BGRA, opaque. The formats are named by their order from the most significant byte.
    bool convert(const Frame& f, video::Image& out) {
        const bool bgr = f.format == WL_SHM_FORMAT_ARGB8888 || f.format == WL_SHM_FORMAT_XRGB8888;
        const bool rgb = f.format == WL_SHM_FORMAT_ABGR8888 || f.format == WL_SHM_FORMAT_XBGR8888;
        const bool deepBgr = f.format == WL_SHM_FORMAT_ARGB2101010 || f.format == WL_SHM_FORMAT_XRGB2101010;
        const bool deepRgb = f.format == WL_SHM_FORMAT_ABGR2101010 || f.format == WL_SHM_FORMAT_XBGR2101010;
        if (!bgr && !rgb && !deepBgr && !deepRgb) {
            FD_WARN("the compositor gives the picture in a format this program does not read (0x{:x})", f.format);
            return false;
        }
        if (out.width != f.width || out.height != f.height || out.plane[0].empty()) out = video::makeBgra(f.width, f.height);
        for (int row = 0; row < f.height; ++row) {
            const uint8_t* src = pixels_ + static_cast<size_t>(f.upsideDown ? f.height - 1 - row : row) * f.stride;
            uint8_t* dst = out.plane[0].data() + static_cast<size_t>(row) * out.stride[0];
            if (bgr) {
                std::memcpy(dst, src, static_cast<size_t>(f.width) * 4);
                for (int x = 0; x < f.width; ++x) dst[x * 4 + 3] = 255;
            } else if (rgb) {
                for (int x = 0; x < f.width; ++x) {
                    dst[x * 4] = src[x * 4 + 2];
                    dst[x * 4 + 1] = src[x * 4 + 1];
                    dst[x * 4 + 2] = src[x * 4];
                    dst[x * 4 + 3] = 255;
                }
            } else {
                for (int x = 0; x < f.width; ++x) {
                    uint32_t p;
                    std::memcpy(&p, src + x * 4, 4);
                    const uint8_t high = static_cast<uint8_t>(p >> 22), middle = static_cast<uint8_t>(p >> 12), low = static_cast<uint8_t>(p >> 2);
                    dst[x * 4] = deepBgr ? low : high;
                    dst[x * 4 + 1] = middle;
                    dst[x * 4 + 2] = deepBgr ? high : low;
                    dst[x * 4 + 3] = 255;
                }
            }
        }
        return true;
    }

    zwlr_virtual_pointer_v1* pointer(Output& o) {
        if (!o.pointer)
            o.pointer = c_.pointersVersion >= 2
                            ? zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(c_.pointers, c_.seat, o.handle)
                            : zwlr_virtual_pointer_manager_v1_create_virtual_pointer(c_.pointers, c_.seat);
        return o.pointer;
    }
    zwlr_virtual_pointer_v1* currentPointer() {
        if (c_.outputs.empty()) return nullptr;
        return pointer(*c_.outputs[std::min(current_, c_.outputs.size() - 1)]);
    }

    // What was asked goes out now, and what the compositor had to say comes in
    void deliver() {
        wl_display_flush(c_.display);
        if (!c_.drain()) lost_ = true;
    }

    bool known(const zwlr_virtual_pointer_v1* p) const {
        for (const auto& o : c_.outputs)
            if (o->pointer == p) return true;
        return false;
    }

    void sendButton(int index, bool down) {
        // 0 left, 1 right, 2 middle, 3 back, 4 forward -> the codes of the kernel
        static const uint32_t codes[] = {0x110, 0x111, 0x112, 0x113, 0x114};
        if (index < 0 || index > 4) return;
        zwlr_virtual_pointer_v1* p = currentPointer();
        if (!p) return;
        if (down) {
            if (!buttons_.emplace(index, p).second) return;  // held already
        } else {
            const auto held = buttons_.find(index);
            if (held == buttons_.end()) return;
            // by the mouse that pressed it, also after a drag onto another output
            if (known(held->second)) p = held->second;
            buttons_.erase(held);
        }
        injected();
        zwlr_virtual_pointer_v1_button(p, time(), codes[index], down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
        zwlr_virtual_pointer_v1_frame(p);
    }

    void sendKeymap(const std::string& text) {
        const size_t size = text.size() + 1;
        const int fd = memoryFile("felidesk-keymap", size);
        if (fd < 0) return;
        if (::write(fd, text.c_str(), size) == static_cast<ssize_t>(size))
            zwp_virtual_keyboard_v1_keymap(virtualKeyboard_, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, static_cast<uint32_t>(size));
        wl_display_flush(c_.display);
        ::close(fd);
    }

    void sendModifiers() {
        zwp_virtual_keyboard_v1_modifiers(virtualKeyboard_, xkb_state_serialize_mods(state_, XKB_STATE_MODS_DEPRESSED),
                                          xkb_state_serialize_mods(state_, XKB_STATE_MODS_LATCHED),
                                          xkb_state_serialize_mods(state_, XKB_STATE_MODS_LOCKED),
                                          xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE));
    }

    // The last key a character is looked for on. The map goes on past it (a key of its own for the euro
    // sign, say), but programs that come through XWayland never receive what is typed there.
    xkb_keycode_t lastKey() const { return std::min<xkb_keycode_t>(xkb_keymap_max_keycode(map_), 255); }

    // With lock_ held. The character on a key of the map of the session, with Shift or AltGr told beside it
    // as it takes (nothing locked: Caps Lock would turn the character into another). False if no key has it.
    bool typeOnOwnKey(xkb_keysym_t symbol) {
        const xkb_mod_index_t shift = xkb_keymap_mod_get_index(map_, XKB_MOD_NAME_SHIFT);
        const xkb_mod_index_t third = xkb_keymap_mod_get_index(map_, "Mod5");
        if (shift == XKB_MOD_INVALID || third == XKB_MOD_INVALID) return false;
        const xkb_mod_mask_t tries[] = {0, 1u << shift, 1u << third, (1u << shift) | (1u << third)};
        const xkb_layout_index_t layouts = xkb_keymap_num_layouts(map_);
        const xkb_layout_index_t now = xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE);
        xkb_state* probe = xkb_state_new(map_);
        if (!probe) return false;
        xkb_keycode_t found = 0;
        xkb_mod_mask_t mods = 0;
        xkb_layout_index_t layout = now;
        for (xkb_layout_index_t turn = 0; turn <= layouts && !found; ++turn) {
            layout = turn ? turn - 1 : now;  // the layout in use first
            for (const xkb_mod_mask_t wanted : tries) {
                xkb_state_update_mask(probe, wanted, 0, 0, 0, 0, layout);
                for (xkb_keycode_t code = xkb_keymap_min_keycode(map_); code <= lastKey() && !found; ++code)
                    if (!keys_.contains(static_cast<int>(code) - 8) && xkb_state_key_get_one_sym(probe, code) == symbol) found = code;
                if (found) {
                    mods = wanted;
                    break;
                }
            }
        }
        xkb_state_unref(probe);
        if (found < 9) return false;
        injected();
        zwp_virtual_keyboard_v1_modifiers(virtualKeyboard_, mods, 0, 0, layout);
        zwp_virtual_keyboard_v1_key(virtualKeyboard_, time(), found - 8, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_key(virtualKeyboard_, time(), found - 8, WL_KEYBOARD_KEY_STATE_RELEASED);
        sendModifiers();
        deliver();
        return true;
    }

    // A key of a virtual keyboard says nothing of Shift and the others: they are told beside it
    void sendKey(int evdev, bool down) {
        injected();
        zwp_virtual_keyboard_v1_key(virtualKeyboard_, time(), static_cast<uint32_t>(evdev),
                                    down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
        xkb_state_update_key(state_, static_cast<xkb_keycode_t>(evdev + 8), down ? XKB_KEY_DOWN : XKB_KEY_UP);
        sendModifiers();
    }

    mutable std::recursive_mutex lock_;
    mutable Compositor c_;
    xkb_context* context_ = nullptr;
    xkb_keymap* map_ = nullptr;
    xkb_state* state_ = nullptr;
    zwp_virtual_keyboard_v1* virtualKeyboard_ = nullptr;
    wl_buffer* buffer_ = nullptr;
    uint8_t* pixels_ = nullptr;
    size_t bufferSize_ = 0;
    int bufferW_ = 0, bufferH_ = 0, bufferStride_ = 0;
    uint32_t bufferFormat_ = 0;
    video::Image panel_;                                // a turned screen before it is stood up
    std::set<int> keys_;                               // evdev codes held
    std::map<int, zwlr_virtual_pointer_v1*> buttons_;   // buttons held, each with the mouse that pressed it
    bool lost_ = false;                                 // the compositor is gone
    size_t current_ = 0;
    int x_ = 0, y_ = 0;
    bool placed_ = false;
};

}  // namespace

bool controlSupported() {
    static const bool answer = [] {
        if (!wanted()) return false;
        Compositor c;
        return c.connect() && c.complete();
    }();
    return answer;
}

std::unique_ptr<x11::Display> openDisplay() {
    auto d = std::unique_ptr<WaylandDisplay>(new WaylandDisplay());
    if (!d->setup()) return nullptr;
    return d;
}

std::string sessionLayout() {
    static std::mutex mutex;
    static std::string name;
    static uint64_t askedAt = 0;
    std::lock_guard lock(mutex);
    if (askedAt && steadyMs() - askedAt < 30'000) return name;
    askedAt = steadyMs();
    name.clear();
    Compositor c;
    if (!c.connect()) return name;
    c.learnKeymap();
    if (c.keymap.empty()) return name;
    xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!context) return name;
    if (xkb_keymap* map = xkb_keymap_new_from_string(context, c.keymap.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)) {
        if (xkb_keymap_num_layouts(map) == 1)
            if (const char* n = xkb_keymap_layout_get_name(map, 0)) name = n;
        xkb_keymap_unref(map);
    }
    xkb_context_unref(context);
    return name;
}

}  // namespace fd::wayland

#else  // built without the Wayland libraries

namespace fd::wayland {
bool controlSupported() { return false; }
std::unique_ptr<x11::Display> openDisplay() { return nullptr; }
std::string sessionLayout() { return {}; }
}  // namespace fd::wayland

#endif
