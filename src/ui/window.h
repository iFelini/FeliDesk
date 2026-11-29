// Base class of all FeliDesk windows: DPI handling, custom frame and input delivery to the
// immediate mode UI, which marks what comes from a remote operator (see remote_policy.h).
#pragma once
#include <string>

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
    HWND owner = nullptr;
};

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

// Native dialogs.
std::vector<std::wstring> pickFiles(HWND owner, bool folders, bool multiple);

}  // namespace fd::ui
