#include "ui/system_pointer.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "core/log.h"
#include "input/remote_guard.h"

namespace fd::ui {
namespace {

// The pointers of the system by number (winuser.h calls them OCR_*): arrow, text, cross, up,
// the resizing ones, not allowed, hand and help. The animated ones that wait are left alone.
constexpr unsigned kArrow = 32512;
constexpr unsigned kDressed[] = {kArrow, 32513, 32515, 32516, 32642, 32643, 32644,
                                 32645,  32646, 32648, 32649, 32651};

std::atomic<bool> gChanged{false};
LPTOP_LEVEL_EXCEPTION_FILTER gPrevious = nullptr;

void restoreSystemPointers() { SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0); }

LONG WINAPI restoreOnCrash(EXCEPTION_POINTERS* what) {
    if (gChanged.exchange(false)) restoreSystemPointers();
    return gPrevious ? gPrevious(what) : EXCEPTION_CONTINUE_SEARCH;
}

void fade(Bytes& pixels, float opacity) {
    for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = static_cast<uint8_t>(pixels[i] * opacity + 0.5f);
}

}  // namespace

PointerUse pointerUse(uint64_t now, uint64_t ownerUsed, uint64_t viewerUsed) {
    constexpr uint64_t rest = input::OwnerMouse::kHoldMs;
    // while the owner holds the mouse it is theirs, whatever the other one does
    if (ownerUsed && now < ownerUsed + rest) return {false, true};
    if (viewerUsed > ownerUsed) return {true, now < viewerUsed + rest};
    return {false, false};
}

video::CursorState arrowShape(uint32_t fill, uint32_t outline, int size) {
    // the arrow of FeliDesk in a box of 24, its tip at (4, 2)
    static constexpr float points[][2] = {{4, 2},      {4, 19.5f},  {8.6f, 15.4f}, {11.6f, 22},
                                          {15, 20.4f}, {12.1f, 14}, {18.5f, 14}};
    constexpr int count = static_cast<int>(std::size(points));
    size = std::clamp(size, 16, 256);
    // a little smaller than the arrow of Windows
    const float scale = size * 0.8f / 32, half = size * 0.75f / 32;
    const float pad = std::ceil(half);
    video::CursorState shape;
    shape.width = shape.height = size;
    shape.hotX = shape.hotY = static_cast<int>(pad);
    shape.pixels.assign(static_cast<size_t>(size) * size * 4, 0);
    float x[count], y[count];
    for (int i = 0; i < count; ++i) {
        x[i] = pad + (points[i][0] - 4) * scale;
        y[i] = pad + (points[i][1] - 2) * scale;
    }
    constexpr int fine = 4;  // samples per side of a pixel
    for (int row = 0; row < size; ++row) {
        for (int column = 0; column < size; ++column) {
            int covered = 0, sum[3] = {};
            for (int s = 0; s < fine * fine; ++s) {
                const float px = column + (s % fine + 0.5f) / fine, py = row + (s / fine + 0.5f) / fine;
                bool inside = false, edge = false;
                for (int i = 0, j = count - 1; i < count; j = i++) {
                    if ((y[i] > py) != (y[j] > py) && px < x[i] + (py - y[i]) * (x[j] - x[i]) / (y[j] - y[i]))
                        inside = !inside;
                    const float dx = x[j] - x[i], dy = y[j] - y[i];
                    const float t = std::clamp(((px - x[i]) * dx + (py - y[i]) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
                    if (std::hypot(px - x[i] - t * dx, py - y[i] - t * dy) <= half) edge = true;
                }
                if (!inside && !edge) continue;
                const uint32_t colour = edge ? outline : fill;
                ++covered;
                for (int c = 0; c < 3; ++c) sum[c] += (colour >> (8 * c)) & 255;  // blue, green, red
            }
            if (!covered) continue;
            uint8_t* p = &shape.pixels[(static_cast<size_t>(row) * size + column) * 4];
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(sum[c] / covered);
            p[3] = static_cast<uint8_t>(covered * 255 / (fine * fine));
        }
    }
    return shape;
}

video::CursorState colouredShape(const video::CursorState& shape, uint32_t rgb) {
    video::CursorState out = shape;
    const int w = shape.width, h = shape.height;
    if (w <= 0 || h <= 0 || shape.pixels.size() != static_cast<size_t>(w) * h * 4) return out;
    const Bytes& in = shape.pixels;
    auto light = [&](size_t i) { return (in[i] * 114 + in[i + 1] * 587 + in[i + 2] * 299) / 1000; };
    bool hasLight = false;
    for (size_t i = 0; i < in.size() && !hasLight; i += 4) hasLight = in[i + 3] > 128 && light(i) > 160;
    for (size_t i = 0; i < in.size(); i += 4) {
        // what was light takes the colour and the dark edge stays; a pointer that is all dark
        // takes the colour as a whole
        const int share = hasLight ? light(i) : 255;
        for (int c = 0; c < 3; ++c) out.pixels[i + c] = static_cast<uint8_t>(((rgb >> (8 * c)) & 255) * share / 255);
    }
    if (hasLight) return out;
    // ... with a white edge around it
    auto solid = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && in[(y * w + x) * 4 + 3] >= 128; };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (solid(x, y)) continue;
            bool beside = false;
            for (int dy = -1; dy <= 1 && !beside; ++dy)
                for (int dx = -1; dx <= 1 && !beside; ++dx) beside = solid(x + dx, y + dy);
            if (beside) std::fill_n(out.pixels.begin() + (y * w + x) * 4, 4, uint8_t{255});
        }
    }
    return out;
}

HCURSOR makeCursor(const video::CursorState& shape) {
    const int w = shape.width, h = shape.height;
    if (w <= 0 || h <= 0 || shape.pixels.size() != static_cast<size_t>(w) * h * 4) return nullptr;
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof header;
    header.bV5Width = w;
    header.bV5Height = -h;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    HBITMAP mask = CreateBitmap(w, h, 1, 1, nullptr);
    HCURSOR created = nullptr;
    if (color && mask && bits) {
        memcpy(bits, shape.pixels.data(), shape.pixels.size());
        ICONINFO info{};
        info.fIcon = FALSE;
        info.xHotspot = static_cast<DWORD>(shape.hotX);
        info.yHotspot = static_cast<DWORD>(shape.hotY);
        info.hbmMask = mask;
        info.hbmColor = color;
        created = CreateIconIndirect(&info);
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    return created;
}

void SystemPointer::enable(const fs::path& marker) {
    marker_ = marker;
    std::error_code ec;
    if (fs::exists(marker_, ec)) {
        FD_WARN("the pointer was left changed by the previous run: putting it back");
        restoreSystemPointers();
        fs::remove(marker_, ec);
    }
    if (!enabled_) gPrevious = SetUnhandledExceptionFilter(restoreOnCrash);
    enabled_ = true;
}

bool SystemPointer::wear(uint32_t colour, bool bright) {
    if (!enabled_) return false;
    if (worn_ && colour == colour_ && bright == bright_) return true;
    if (!worn_) {
        originals_.clear();
        for (const unsigned id : kDressed) {
            video::CursorState shape;
            const HCURSOR cursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(id));
            if (cursor && video::readCursor(cursor, shape)) originals_.emplace_back(id, std::move(shape));
        }
        // nothing is changed without the means to notice, at the next start, that it was
        if (originals_.empty() || originals_.front().first != kArrow || !writeFileAtomic(marker_, "1", 1)) {
            FD_WARN("the system pointer cannot be changed");
            return enabled_ = false;  // not tried again until the next start
        }
        worn_ = gChanged = true;
    }
    std::vector<std::pair<HCURSOR, video::CursorState>> standIns;
    bool arrow = false;
    for (const auto& [id, original] : originals_) {
        video::CursorState look =
            id == kArrow ? arrowShape(colour, 0xFFFFFF, original.width) : colouredShape(original, colour);
        if (!bright) fade(look.pixels, kFadedPointer);
        const HCURSOR made = makeCursor(look);
        if (!made) continue;
        if (!SetSystemCursor(made, id)) {  // on success Windows owns and destroys it
            DestroyCursor(made);
            continue;
        }
        arrow = arrow || id == kArrow;
        // The viewer colours pointers itself: it gets the arrow in white edged in black, which
        // becomes ours in its colour, and the others as they were.
        standIns.emplace_back(LoadCursorW(nullptr, MAKEINTRESOURCEW(id)),
                              id == kArrow ? arrowShape(0xFFFFFF, 0x000000, original.width) : original);
    }
    video::setCursorStandIns(std::move(standIns));
    if (!arrow) {
        FD_WARN("the system pointer cannot be changed");
        takeOff();
        return enabled_ = false;
    }
    colour_ = colour;
    bright_ = bright;
    return true;
}

void SystemPointer::takeOff() {
    if (!worn_) return;
    restoreSystemPointers();
    video::setCursorStandIns({});
    std::error_code ec;
    fs::remove(marker_, ec);
    worn_ = gChanged = false;
}

SystemPointer& systemPointer() {
    static SystemPointer pointer;
    return pointer;
}

}  // namespace fd::ui
