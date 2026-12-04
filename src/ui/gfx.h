// The drawing surface in device independent pixels: Direct2D / DirectWrite on Windows (sharing
// one Direct3D device with the video renderer), Cairo on Linux. The two have the same interface.
#pragma once
#ifdef _WIN32
#include <d2d1_3.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <wincodec.h>
#else
#include <cairo/cairo.h>
#endif

#include <map>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include "video/d3d.h"
#else
#include "ui/uicompat.h"
#endif

namespace fd::ui {

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    constexpr Color() = default;
    constexpr Color(uint32_t rgb, float alpha = 1.0f)
        : r(((rgb >> 16) & 255) / 255.0f), g(((rgb >> 8) & 255) / 255.0f), b((rgb & 255) / 255.0f), a(alpha) {}
    Color alpha(float value) const {
        Color c = *this;
        c.a = value;
        return c;
    }
#ifdef _WIN32
    D2D1_COLOR_F d2d() const { return {r, g, b, a}; }
#endif
};

// Palette taken from the design reference.
namespace theme {
inline constexpr uint32_t kBlue = 0x3379FF;
inline constexpr uint32_t kBlueDeep = 0x1F63EE;
inline constexpr uint32_t kWhite = 0xFFFFFF;
inline constexpr uint32_t kBlack = 0x000000;
inline constexpr uint32_t kInk = 0x14131A;        // text on white pills
inline constexpr uint32_t kWarm = 0x432C28;       // brown of the upper background
inline constexpr uint32_t kWarmDeep = 0x2A1E20;
inline constexpr uint32_t kNight = 0x121A31;      // navy of the lower background
inline constexpr uint32_t kPanel = 0x1B181C;      // opaque floating panels
inline constexpr uint32_t kDanger = 0xE5484D;
inline constexpr uint32_t kSuccess = 0x3DD68C;
inline constexpr uint32_t kWarning = 0xF5A524;
inline const Color kText{0xFFFFFF, 0.96f};
inline const Color kTextSoft{0xFFFFFF, 0.66f};
inline const Color kTextDim{0xFFFFFF, 0.44f};
inline const Color kLine{0xFFFFFF, 0.09f};
inline const Color kLineStrong{0xFFFFFF, 0.18f};
inline const Color kCard{0xFFFFFF, 0.028f};
inline const Color kChip{0xFFFFFF, 0.07f};
inline const Color kChipHover{0xFFFFFF, 0.13f};
}  // namespace theme

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w / 2; }
    float cy() const { return y + h / 2; }
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Rect inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    Rect inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    // Splits off a strip and shrinks this rectangle.
    Rect takeTop(float n, float gap = 0) {
        Rect r{x, y, w, n};
        y += n + gap;
        h -= n + gap;
        return r;
    }
    Rect takeBottom(float n, float gap = 0) {
        Rect r{x, y + h - n, w, n};
        h -= n + gap;
        return r;
    }
    Rect takeLeft(float n, float gap = 0) {
        Rect r{x, y, n, h};
        x += n + gap;
        w -= n + gap;
        return r;
    }
    Rect takeRight(float n, float gap = 0) {
        Rect r{x + w - n, y, n, h};
        w -= n + gap;
        return r;
    }
#ifdef _WIN32
    D2D1_RECT_F d2d() const { return {x, y, x + w, y + h}; }
#endif
};

enum class Weight { Light = 300, Regular = 400, Medium = 500, SemiBold = 600 };
enum class Align { Start, Center, End };

struct TextStyle {
    float size = 14;
    Weight weight = Weight::Regular;
    Color color = theme::kText;
    Align align = Align::Start;
    Align valign = Align::Center;
    bool wrap = false;
    float spacing = 0;  // extra letter spacing
};

#ifdef _WIN32
// Process-wide factories, fonts and the GPU device used by all windows.
class GfxCore {
public:
    static GfxCore& get();
    const video::Device& device() const { return device_; }
    ID2D1Factory3* d2d() const { return factory_.Get(); }
    ID2D1Device2* d2dDevice() const { return d2dDevice_.Get(); }
    IDWriteFactory5* dwrite() const { return dwrite_.Get(); }
    IDWriteTextFormat* format(float size, Weight weight);
    void recreateDevice();  // after a device-removed error
    uint64_t generation() const { return generation_; }

private:
    GfxCore();
    void loadFonts();
    video::Device device_;
    ComPtr<ID2D1Factory3> factory_;
    ComPtr<ID2D1Device2> d2dDevice_;
    ComPtr<IDWriteFactory5> dwrite_;
    ComPtr<IDWriteFontCollection1> fonts_;
    ComPtr<IDWriteInMemoryFontFileLoader> loader_;
    std::wstring family_ = L"Segoe UI";
    std::map<std::pair<int, int>, ComPtr<IDWriteTextFormat>> formats_;
    uint64_t generation_ = 0;
};

class Canvas {
public:
    // A transparent canvas shows the desktop where nothing opaque is drawn; its window
    // needs WS_EX_NOREDIRECTIONBITMAP.
    void attach(HWND window, bool transparent = false);
    void reset();
    // Resizes the swap chain to the client area if needed and returns the back buffer.
    ID3D11Texture2D* prepare();
    void begin();  // starts Direct2D drawing on the back buffer
    // Presents; false if the device was lost. `atOnce` (without vsync) lets the screen take the
    // picture while it is being refreshed, if the system allows: sooner, but it may show a cut line.
    bool end(bool vsync = true, bool atOnce = false);
    static bool canPresentAtOnce();
    float scale() const { return scale_; }
    void setScale(float scale) { scale_ = scale; }
    float width() const { return pixelW_ / scale_; }
    float height() const { return pixelH_ / scale_; }

    void clear(const Color& color);
    void fill(const Rect& r, const Color& color, float radius = 0);
    void stroke(const Rect& r, const Color& color, float radius = 0, float width = 1, bool dashed = false);
    void circle(float cx, float cy, float radius, const Color& color);
    void ring(float cx, float cy, float radius, const Color& color, float width = 1);
    void arc(float cx, float cy, float radius, float startDeg, float sweepDeg, const Color& color, float width);
    void line(float x1, float y1, float x2, float y2, const Color& color, float width = 1);
    void gradient(const Rect& r, const std::vector<std::pair<float, Color>>& stops, float x1, float y1, float x2,
                  float y2, float radius = 0);
    void glow(float cx, float cy, float rx, float ry, const Color& color);
    void stripes(const Rect& r, float radius, const Color& color);  // diagonal hatching
    void backdrop();                                                // the window background
    // Size in pixels of a picture file, scaled to at most 640; false if it cannot be shown.
    bool pictureSize(const std::wstring& file, float& width, float& height);
    // Draws it into `r`, with rounded corners. Call pictureSize first.
    void picture(const std::wstring& file, const Rect& r, float radius);
    void text(std::wstring_view s, const Rect& r, const TextStyle& style);
    float textWidth(std::wstring_view s, float size, Weight weight = Weight::Regular, float spacing = 0);
    float textHeight(std::wstring_view s, float width, float size, Weight weight = Weight::Regular);
    // Caret position <-> character index for single-line editing.
    float caretX(std::wstring_view s, size_t index, float size, Weight weight);
    size_t indexAt(std::wstring_view s, float x, float size, Weight weight);
    // SVG-like path in a 24x24 box, stroked (or filled) into `r`.
    void path(const char* data, const Rect& r, const Color& color, float strokeWidth = 1.5f, bool filled = false);
    void logo(const Rect& r);  // the FeliDesk mark
    void bitmap(const uint8_t* bgra, int width, int height, const Rect& r);
    void pushClip(const Rect& r);
    void popClip();
    void pushOpacity(float opacity);
    void popOpacity();

private:
    ID2D1SolidColorBrush* brush(const Color& c);
    ID2D1Bitmap* loadPicture(const std::wstring& file);
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> pictures_;  // empty entry: unreadable
    ComPtr<IDWriteTextLayout> layout(std::wstring_view s, float w, float h, const TextStyle& style);
    ID2D1PathGeometry* geometry(const char* data);

    HWND window_ = nullptr;
    bool transparent_ = false;
    UINT swapFlags_ = 0;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionTarget> compositionTarget_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<ID3D11Texture2D> back_;
    ComPtr<ID2D1DeviceContext2> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<ID2D1SolidColorBrush> solid_;
    ComPtr<ID2D1StrokeStyle> round_, dashed_;
    std::map<const char*, ComPtr<ID2D1PathGeometry>> geometries_;
    ComPtr<ID2D1Bitmap> backdrop_;  // computed once per window size
    UINT backdropW_ = 0, backdropH_ = 0;
    UINT pixelW_ = 1, pixelH_ = 1;
    float scale_ = 1;
    uint64_t generation_ = 0;
};

#else
// The Linux canvas: Cairo draws into a picture in memory the size of the window, which is then copied
// to the window (ui/window_x11.cpp). Text is laid out here from the bundled Outfit fonts (FreeType).
class Canvas {
public:
    Canvas();
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // A window of X11 (its id); `transparent` is not supported on Linux and is ignored.
    void attach(HWND window, bool transparent = false);
    void reset();
    // The size of the window in pixels: the picture is made again when it changes.
    void resize(int pixelWidth, int pixelHeight);
    void begin();                  // starts a frame
    // Copies the finished frame to the window; false if there is nothing to copy.
    bool end(bool vsync = true);
    float scale() const { return scale_; }
    void setScale(float scale) { scale_ = scale; }
    float width() const { return pixelW_ / scale_; }
    float height() const { return pixelH_ / scale_; }
    // The picture drawn so far, BGRA with premultiplied alpha, for the code that needs the pixels.
    const uint8_t* pixels(int& width, int& height, int& stride) const;

    void clear(const Color& color);
    void fill(const Rect& r, const Color& color, float radius = 0);
    void stroke(const Rect& r, const Color& color, float radius = 0, float width = 1, bool dashed = false);
    void circle(float cx, float cy, float radius, const Color& color);
    void ring(float cx, float cy, float radius, const Color& color, float width = 1);
    void arc(float cx, float cy, float radius, float startDeg, float sweepDeg, const Color& color, float width);
    void line(float x1, float y1, float x2, float y2, const Color& color, float width = 1);
    void gradient(const Rect& r, const std::vector<std::pair<float, Color>>& stops, float x1, float y1, float x2,
                  float y2, float radius = 0);
    void glow(float cx, float cy, float rx, float ry, const Color& color);
    void stripes(const Rect& r, float radius, const Color& color);  // diagonal hatching
    void backdrop();                                                // the window background
    bool pictureSize(const std::wstring& file, float& width, float& height);
    void picture(const std::wstring& file, const Rect& r, float radius);
    void text(std::wstring_view s, const Rect& r, const TextStyle& style);
    float textWidth(std::wstring_view s, float size, Weight weight = Weight::Regular, float spacing = 0);
    float textHeight(std::wstring_view s, float width, float size, Weight weight = Weight::Regular);
    float caretX(std::wstring_view s, size_t index, float size, Weight weight);
    size_t indexAt(std::wstring_view s, float x, float size, Weight weight);
    void path(const char* data, const Rect& r, const Color& color, float strokeWidth = 1.5f, bool filled = false);
    void logo(const Rect& r);  // the FeliDesk mark
    void bitmap(const uint8_t* bgra, int width, int height, const Rect& r);
    // An opaque BGRA picture of the other screen, scaled into `r` (smoothly), without copying it first.
    void frame(const uint8_t* bgra, int width, int height, int stride, const Rect& r);
    void pushClip(const Rect& r);
    void popClip();
    void pushOpacity(float opacity);
    void popOpacity();

private:
    struct Impl;
    Impl* impl_ = nullptr;
    HWND window_ = 0;
    int pixelW_ = 1, pixelH_ = 1;
    float scale_ = 1;
    friend struct CanvasAccess;
};

#endif  // _WIN32

}  // namespace fd::ui
