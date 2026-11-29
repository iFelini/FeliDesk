// FeliDesk entry point.
#include <windows.h>

#include <knownfolders.h>
#include <objbase.h>
#include <shellapi.h>

#include "ui/app.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    using namespace fd;
    // Libraries loaded while running come only from System32; those bound at start-up are
    // covered by /DEPENDENTLOADFLAG. A DLL planted next to the program is never picked up.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    ui::AppOptions options;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--minimized") {
            options.minimized = true;
        } else if (a == L"--data-dir" && i + 1 < argc) {
            std::error_code ec;
            options.dataDirectory = fs::absolute(argv[++i], ec);
            options.customData = true;
        }
    }
    LocalFree(argv);
    if (options.dataDirectory.empty()) {
        std::error_code ec;
        const fs::path folder = exePath().parent_path();
        // The portable edition keeps everything next to the program.
        options.portable = fs::exists(folder / L"portable.flag", ec);
        options.dataDirectory =
            options.portable ? folder / L"data" : knownFolder(FOLDERID_RoamingAppData) / L"FeliDesk";
    }
    const int result = ui::App::get().run(options);
    CoUninitialize();
    return result;
}
