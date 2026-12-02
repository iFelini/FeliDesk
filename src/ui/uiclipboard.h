// The clipboard as the text fields of the interface use it, on Linux (ui/app_linux.cpp keeps it).
#pragma once
#include <string>
#include <string_view>

namespace fd::ui {
#ifndef _WIN32
std::wstring uiClipboardText();
void uiSetClipboardText(std::wstring_view text);
#endif
}  // namespace fd::ui
