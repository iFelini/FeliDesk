// The few Windows types that code shared by both systems uses, for Linux: sizes and positions
// on the screen, and the arithmetic helper that goes with them.
#pragma once
#ifndef _WIN32
#include <cstdint>

struct RECT {
    long left = 0, top = 0, right = 0, bottom = 0;
};
struct POINT {
    long x = 0, y = 0;
};
using UINT = unsigned int;
using DWORD = unsigned long;

// a * b / c rounded to the nearest, halves away from zero, as the Windows function of this name
inline int MulDiv(int number, int numerator, int denominator) {
    if (denominator == 0) return -1;
    const long long product = static_cast<long long>(number) * numerator;
    const long long half = denominator / 2 * ((product < 0) == (denominator < 0) ? 1 : -1);
    return static_cast<int>((product + half) / denominator);
}
#endif
