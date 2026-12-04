// Base class of all FeliDesk windows: DPI handling, custom frame and input delivery to the
// immediate mode UI, which marks what comes from a remote operator (see remote_policy.h).
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ui/widgets.h"

namespace fd::ui {

struct WindowOptions {
    std::wstring title;
    float width = 900, height = 620;
    float minWidth = 320, minHeight = 240;
    bool customFrame = false;  // title bar drawn by the window itself
    bool resizable = true;
    bool topmost = false;
    bool toolWindow = false;  // no taskbar entry
    bool noActivate = false;
    float titleBar = 64;      // draggable height with a custom frame
    bool transparent = false;  // no frame and no background: the window draws its own shape
    bool clickThrough = false;    // a mark over the desktop: the mouse goes to what is beneath
    bool outOfCapture = false;    // seen here, absent from the picture sent to others
    HWND owner{};
    float corner = 0;  // Linux: the radius of the rounded outline cut out of a frameless window (Windows draws its own)
    bool acceptDrops = false;  // Linux: files may be dragged into it (Windows asks for it on the window)
};

#ifdef _WIN32
class Window {
public:
    Window() : ui_(canvas_) {}
    virtual ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool create(const WindowOptions& options);
    HWND hwnd() const { return hwnd_; }
    void show(bool activate = true);
    void hide() { ShowWindow(hwnd_, SW_HIDE); }
    bool visible() const { return IsWindowVisible(hwnd_) != 0; }
    void invalidate() const { InvalidateRect(hwnd_, nullptr, FALSE); }
    void destroy();
    void bringToFront();

protected:
    virtual void draw(Ui& ui) = 0;
    // Drawn straight into the back buffer before Direct2D (used for video).
    virtual bool drawUnderlay(ID3D11Texture2D* backBuffer) { return false; }
    virtual void onClose() { destroy(); }
    virtual void onDestroyed() {}
    virtual LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    void renderFrame();
    // Whether the latest click or key press in this window came from the remote operator.
    bool remoteInteraction() const { return remoteAction_; }
    float dpiScale() const { return canvas_.scale(); }
    Rect clientRect() const { return {0, 0, canvas_.width(), canvas_.height()}; }
    // Paints the signature warm-to-night background.
    void background(Canvas& c);
    // Window buttons for custom frames; returns the width they use.
    float windowButtons(Ui& ui, const Rect& bar, bool minimize, bool maximize);
    void resizeToDips(float width, float height);

    Canvas canvas_;
    Ui ui_;
    HWND hwnd_ = nullptr;
    WindowOptions options_;
    bool vsync_ = true;
    bool atOnce_ = false;  // without vsync: present without waiting for the screen to be refreshed

private:
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT hitTest(LPARAM lParam);
    void noteOrigin(UINT message);
    bool remoteAction_ = false;
    bool remoteKey_ = false;
    bool inFrame_ = false;
    bool tracking_ = false;
    bool timer_ = false;
};

#else
class Window {
public:
    Window();
    virtual ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool create(const WindowOptions& options);
    HWND hwnd() const { return hwnd_; }
    void show(bool activate = true);
    void hide();
    bool visible() const;
    void invalidate();  // any thread
    void destroy();
    void bringToFront();
    void moveTo(int x, int y);               // the position of the window on the screen, in pixels
    void setFullscreen(bool fullscreen);
    bool fullscreen() const { return fullscreen_; }
    void setTitle(const std::wstring& title);
    void requestAttention();                  // the window asks for the person's eyes
    // Cuts the window to a polygon and a rounded rectangle (either may be empty), in pixels
    void cutOutline(const std::vector<POINT>& polygon, const RECT& rounded, int radius);

    // Called by the main loop (ui/window_x11.cpp)
    void paintIfWanted();
    bool animating() const { return animating_; }

protected:
    virtual void draw(Ui& ui) = 0;
    virtual void onClose() { destroy(); }
    virtual void onDestroyed() {}
    // The frame just drawn is on the screen.
    virtual void presented() {}
    // Every event of the X server for this window, before the interface sees it (an XEvent*): true if
    // it was dealt with here and the interface must not see it.
    virtual bool onRaw(void* xevent) { return false; }
    // Whether the keys must come as they are, before the input method of the desktop takes in dead keys
    // and sequences to compose.
    virtual bool wantsRawKeys() { return false; }
    // What a key press writes (an XEvent*), UTF-8, with the dead keys before it. Once for each press.
    std::string textOf(void* xevent);
    void* xDisplay() const;  // the connection with the X server of the windows (an Xlib Display*)
    // Called at every round of the main loop. Returns how long, in ms, the loop may wait at most before
    // calling again (-1: nothing is due).
    virtual int everyRound() { return -1; }
    // What the X server says is held right now, if nothing newer is waiting to be handled (false then): the
    // mask of the buttons, where the pointer is over the window (DIPs), and the keys, one bit each.
    bool heldNow(unsigned& buttons, float& x, float& y, char (&keys)[32]) const;
    // Files dragged into the window (with acceptDrops): whether they would be taken now, and what to do
    // with them. The paths are those of files of this computer.
    virtual bool acceptsDrop() { return false; }
    virtual void onDrop(const std::vector<std::wstring>& paths) {}
    // The messages of the windows of Windows that the code above knows (WM_KEYDOWN, WM_CLOSE). The base
    // class does what every window does with them.
    virtual LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    void renderFrame();
    // Whether the latest click or key press in this window came from the remote operator.
    bool remoteInteraction() const { return remoteAction_; }
    float dpiScale() const { return canvas_.scale(); }
    Rect clientRect() const { return {0, 0, canvas_.width(), canvas_.height()}; }
    // Paints the signature warm-to-night background.
    void background(Canvas& c);
    // Window buttons for custom frames; returns the width they use.
    float windowButtons(Ui& ui, const Rect& bar, bool minimize, bool maximize);
    void resizeToDips(float width, float height);

    Canvas canvas_;
    Ui ui_;
    HWND hwnd_ = 0;
    WindowOptions options_;
    bool vsync_ = true;

private:
    friend struct WindowEvents;
    struct X;
    std::unique_ptr<X> x_;
    void onEvent(void* xevent);
    void focusIfShown();
    bool onDrag(void* xevent);  // the messages of dragging and dropping (XDND)
    unsigned long dragSource_ = 0;  // the window files are being dragged from
    bool dragHasFiles_ = false, dropPending_ = false;
    void noteOrigin(bool pointer, bool key);
    bool remoteAction_ = false;
    bool remoteKey_ = false;
    bool inFrame_ = false;
    std::atomic<bool> wanted_{true};
    bool animating_ = false;
    bool maximized_ = false;
    bool fullscreen_ = false;
};

// Handles what happened to every window since the last call, for at most `timeoutMs` when nothing
// did, and paints the windows that need it. False once no window is left.
bool processWindowEvents(int timeoutMs);
// Ctrl+Alt+End from anywhere on the screen, asked of the X server while `wanted`: what ends a session at once.
// (Not Ctrl+Alt+F12 as on Windows: on Linux Ctrl+Alt with a function key changes virtual console.) False if it cannot be had (another program holds it; Wayland gives no such thing to a program).
bool holdStopKey(bool wanted, std::function<void()> pressed = {});
bool stopKeyHeld();
// Makes processWindowEvents return at once (from any thread): something happened that it should look at.
void wakeWindowEvents();
// The pointer shape of the window being drawn.
void setPointerShape(HCURSOR shape);
// A pointer shape from a picture (BGRA, straight alpha) with its hot spot; 0 if it cannot be made.
HCURSOR createPointerShape(const uint8_t* bgra, int width, int height, int hotX, int hotY);
void destroyPointerShape(HCURSOR shape);

#endif  // _WIN32

// Native dialogs (the file chooser of the system).
std::vector<std::wstring> pickFiles(HWND owner, bool folders, bool multiple);

}  // namespace fd::ui
