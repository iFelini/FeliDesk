#include "input/power_policy.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>

namespace fd::input {
namespace {

std::wstring lower(std::wstring_view text) {
    std::wstring out(text);
    if (!out.empty()) CharLowerBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}

// Names may carry an access key marker, a shortcut after a tab or surrounding spaces.
std::wstring plainName(std::wstring_view name) {
    std::wstring out;
    for (wchar_t c : lower(name)) {
        if (c == L'\t' || c == L'\n' || c == L'\r') break;
        if (c != L'&') out += c;
    }
    while (!out.empty() && (std::iswspace(out.back()) || out.back() == L'.' || out.back() == L'…')) out.pop_back();
    size_t start = 0;
    while (start < out.size() && std::iswspace(out[start])) ++start;
    return out.substr(start);
}

}  // namespace

bool isPowerKey(const InputEvent& e) {
    if (e.type != static_cast<uint8_t>(InputType::Key)) return false;
    if (e.vk == VK_SLEEP) return true;
    // ACPI keys: E0 5E power, E0 5F sleep, E0 63 wake
    const bool extended = (e.flags & kInputExtended) != 0;
    return extended && (e.scan == 0x5E || e.scan == 0x5F || e.scan == 0x63);
}

bool isShellProcess(std::wstring_view executable) {
    static constexpr const wchar_t* shell[] = {
        L"explorer.exe",       L"startmenuexperiencehost.exe", L"shellexperiencehost.exe",
        L"shellhost.exe",      L"searchhost.exe",              L"searchapp.exe",
        L"systemsettings.exe", L"logonui.exe",
    };
    const std::wstring name = lower(executable);
    return std::any_of(std::begin(shell), std::end(shell), [&](const wchar_t* s) { return name == s; });
}

bool isPowerControl(const UiTarget& target) {
    if (!isShellProcess(target.process)) return false;
    const std::wstring id = lower(target.automationId);
    for (const wchar_t* part : {L"powerbutton", L"powerflyout", L"shutdown", L"restart", L"hibernate"})
        if (id.find(part) != std::wstring::npos) return true;
    if (id == L"sleep" || id == L"sleepbutton") return true;
    // Italian and English names of the Start menu, quick settings, Settings and Win+X entries
    static constexpr const wchar_t* names[] = {
        L"accensione",           L"alimentazione",          L"arresta",
        L"arresta il sistema",   L"arresta ora",            L"riavvia",
        L"riavvia il sistema",   L"riavvia ora",            L"riavvia subito",
        L"sospendi",             L"sospensione",            L"iberna",
        L"aggiorna e arresta",   L"aggiorna e riavvia",     L"arresta o disconnetti",
        L"arresta il computer",  L"riavvia il computer",    L"power",
        L"shut down",            L"shut down now",          L"restart",
        L"restart now",          L"sleep",                  L"hibernate",
        L"update and shut down", L"update and restart",     L"shut down or sign out",
        L"shut down the pc",     L"restart the pc",
    };
    const std::wstring name = plainName(target.name);
    return std::any_of(std::begin(names), std::end(names), [&](const wchar_t* n) { return name == n; });
}

bool isShutdownDialogTitle(std::wstring_view title) {
    const std::wstring name = plainName(title);
    return name == L"arresta il sistema" || name == L"arresta windows" || name == L"shut down windows";
}

bool isPowerCommand(std::wstring_view text) {
    const std::wstring command = lower(text);
    for (const wchar_t* part : {L"shutdown", L"stop-computer", L"restart-computer", L"suspend-computer",
                                L"setsuspendstate", L"powrprof", L"win32shutdown", L"exitwindowsex",
                                L"psshutdown", L"tsshutdn", L"slidetoshutdown", L"-method reboot",
                                L"-methodname reboot"})
        if (command.find(part) != std::wstring::npos) return true;
    return false;
}

}  // namespace fd::input
