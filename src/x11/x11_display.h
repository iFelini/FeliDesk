// The X11 side of the program with a screen on Linux: capturing the screen and the pointer, and
// applying remote mouse and keyboard events. One connection to the X server serves both.
// (Wayland needs another way: see docs/LINUX.md.)
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "core/util.h"
#include "video/cpu_image.h"

namespace fd::x11 {

struct Monitor {
    int index = 0;
    std::string name;  // "HDMI-1", or "screen" when the server has no RandR
    int x = 0, y = 0, width = 0, height = 0;  // position on the X screen, in pixels
    bool primary = false;
};

struct CursorImage {
    bool visible = true;
    int x = 0, y = 0;  // the hot spot, on the X screen
    uint64_t serial = 0;  // changes with the shape
    int width = 0, height = 0, hotX = 0, hotY = 0;
    Bytes pixels;  // BGRA, straight alpha
};

// Makes Xlib safe for several threads; once, before any other call into it.
void initThreads();

// True when the X server this program talks to is the compatibility layer of a Wayland desktop
// (XWayland): this program can then look at and control other computers, but it cannot capture this
// screen, and the input it injects reaches only other X programs. Asked once.
bool underWayland();

// The screen of this computer and the way to act on it. On X11 it speaks to the X server (this class); on the
// Wayland desktops that offer the protocols for it (niri, Sway, Hyprland) open() gives one that speaks to
// the compositor instead (wayland/wayland_display).
class Display {
public:
    // Connects to `name` (default: $DISPLAY). Null if there is no X server to talk to, or the
    // extensions this needs (XTest, XFixes) are missing. Without a name, in such a Wayland session,
    // the compositor.
    static std::unique_ptr<Display> open(const char* name = nullptr);
    virtual ~Display();
    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;

    virtual std::vector<Monitor> monitors();
    // Copies the picture of a monitor, as BGRA with an opaque alpha. False if it cannot be read.
    virtual bool capture(const Monitor& monitor, video::Image& out);
    virtual bool cursor(CursorImage& out);
    // The whole X screen, for the size of what "0..65535" means when no monitor is chosen.
    virtual int screenWidth() const { return screenW_; }
    virtual int screenHeight() const { return screenH_; }
    virtual const char* captureName() const { return "X11"; }

    // ---- what the remote side does (XTest: real input events, as from a keyboard and a mouse) ----
    // A position on the X screen.
    virtual void movePointer(int x, int y);
    // Mouse buttons as the protocol numbers them: 0 left, 1 right, 2 middle, 3 X1 (back), 4 X2 (forward).
    virtual void button(int index, bool down);
    // Wheel in notches of 120, as Windows counts: positive is up (or right).
    virtual void wheel(int delta, bool horizontal);
    // A key by its evdev code (KEY_A = 30 ...), held until it is released.
    virtual void key(int evdev, bool down);
    // The key (evdev code) that writes this keysym by itself on the keyboard here, in the layout in use
    // first; 0 if none does. For a shortcut that arrives as its letter.
    virtual int keyWriting(unsigned long keysym);
    // A character typed whatever the layout is: on its own key of the layout in use, with Shift or AltGr
    // as it takes, when there is one; else on a spare key of the keyboard that is lent to it. A few such
    // keys are kept lent while typing goes on (a program that reads the keyboard map after the key arrives
    // must still find the character there); releaseAll() gives them back.
    virtual void typeCharacter(char32_t character);
    virtual void releaseAll();  // every key and button this has pressed, and the keys that were lent
    virtual void releaseButtons();
    virtual bool buttonsHeld() const;
    // The desktop this speaks to is gone: nothing sent will arrive, and open() must be asked anew.
    virtual bool lost() const { return false; }

    // For checks of this code: the connection itself.
    void* xDisplay() const { return display_; }

protected:
    Display();

private:
    bool setup(const char* name);
    void flush();

    mutable std::mutex mutex_;
    void* display_ = nullptr;  // ::Display*
    unsigned long root_ = 0;
    int screen_ = 0, screenW_ = 0, screenH_ = 0, depth_ = 0;
    bool shm_ = false;
    bool randr_ = false;
    int minKeycode_ = 8, maxKeycode_ = 255;
    // a shared memory picture, reused while its size stays
    struct Shm;
    std::unique_ptr<Shm> image_;
    struct Lent {
        int keycode;
        unsigned long symbol;
        uint64_t used;
    };
    std::vector<Lent> lent_;
    uint64_t useCounter_ = 0;
    void giveBackLent();       // with mutex_ held
    bool typeOnOwnKey(unsigned long keysym);   // with mutex_ held; false if no key of the layout will do
    bool typeOnLentKey(unsigned long keysym);  // with mutex_ held
    std::set<int> keys_;       // evdev codes held
    unsigned buttons_ = 0;     // X button numbers held, as bits
};

}  // namespace fd::x11
