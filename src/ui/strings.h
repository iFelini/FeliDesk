// Italian / English texts and human readable formatting. Both languages live next to the
// place where they are used: tr(L"Italiano", L"English").
#pragma once
#include <string>

#include "session/viewer_session.h"

namespace fd::ui {

void setLanguage(const std::string& code);  // "it", "en" or "" for the Windows language
bool italian();
inline const wchar_t* tr(const wchar_t* it, const wchar_t* en) { return italian() ? it : en; }

std::wstring formatId(const std::string& id);      // 482 913 770
std::wstring formatCode(const std::string& code);  // K7M Q2X
std::wstring formatBytes(double bytes);
std::wstring formatDuration(uint64_t seconds);
std::wstring formatWhen(int64_t unixTime);
std::wstring initials(const std::string& name);
std::wstring endReasonText(const std::string& reason);
std::wstring connectErrorText(const std::string& error);
std::wstring serverErrorText(const std::string& error);
std::wstring transferErrorText(const std::string& error);

}  // namespace fd::ui
