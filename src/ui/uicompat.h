// The names of Windows that the interface code shared by both systems uses, for Linux: handles,
// key codes, pointer shapes and a few message numbers. The windows of Linux (ui/window_x11.cpp)
// speak the same language to the code above them, so most of the interface is written once.
#pragma once
#ifndef _WIN32
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <ctime>

#include "core/util.h"

using LONG = long;
using HWND = unsigned long;   // an X11 window
using HMONITOR = void*;
using HCURSOR = int;          // a pointer shape: one of the IDC_ values
using LRESULT = intptr_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;

// virtual-key codes: the keys that text fields and shortcuts care about
enum : unsigned {
    VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0D, VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12,
    VK_ESCAPE = 0x1B, VK_SPACE = 0x20, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_END = 0x23, VK_HOME = 0x24,
    VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2D, VK_DELETE = 0x2E,
    VK_F11 = 0x7A,
    VK_LWIN = 0x5B, VK_F4 = 0x73, VK_LSHIFT = 0xA0, VK_LCONTROL = 0xA2, VK_LMENU = 0xA4,
};

// pointer shapes
enum : int { IDC_ARROW = 0, IDC_HAND = 1, IDC_IBEAM = 2, IDC_SIZEWE = 3, IDC_SIZENS = 4, IDC_SIZEALL = 5, IDC_NONE = 6 };
inline HCURSOR LoadCursorW(void*, int shape) { return shape; }
namespace fd::ui {
// Applies a shape to the window that is being drawn (window_x11.cpp)
void setPointerShape(HCURSOR shape);
}
inline void SetCursor(HCURSOR shape) { fd::ui::setPointerShape(shape); }

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
// the window repaints when something happens to it: asking again changes nothing
inline int InvalidateRect(HWND, const void*, int) { return 1; }

// the checked versions of the C library of Windows
template <size_t N, class... A>
int swprintf_s(wchar_t (&buffer)[N], const wchar_t* format, A... args) {
    return std::swprintf(buffer, N, format, args...);
}
inline int localtime_s(std::tm* out, const std::time_t* t) { return localtime_r(t, out) ? 0 : 1; }
inline int _wtoi(const wchar_t* text) { return static_cast<int>(std::wcstol(text, nullptr, 10)); }
// the beep of the system: the terminal bell of a desktop is not worth having
inline constexpr int MB_ICONWARNING = 0x30, MB_ICONASTERISK = 0x40;
inline void MessageBeep(int) {}

// the messages a window passes to the code that derives from it
enum : unsigned { WM_CLOSE = 0x0010, WM_KEYDOWN = 0x0100, WM_CHAR = 0x0102 };
inline constexpr int SW_SHOWNORMAL = 1;
#endif
