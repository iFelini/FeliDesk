#include "ui/app_icon.h"

#include <commctrl.h>
#include <knownfolders.h>
#include <shobjidl.h>

#include <propkey.h>  // needs the shell headers above

#include <map>
#include <string>

#include "core/image.h"
#include "core/log.h"

namespace fd::ui {

namespace {
constexpr int kIconResource = 101;
}  // namespace

HICON appIcon(int pixels) {
    static std::map<int, HICON> cache;  // user interface thread only
    HICON& icon = cache[pixels];
    // picks the exact size when the resource has it, otherwise scales a larger one down
    if (!icon && FAILED(LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kIconResource), pixels,
                                              pixels, &icon)))
        icon = nullptr;
    return icon;
}

fs::path iconPicture(int pixels, const fs::path& folder) {
    HICON icon = appIcon(pixels);
    ICONINFO info{};
    if (!icon || !GetIconInfo(icon, &info)) return {};
    Bitmap image;
    image.width = image.height = pixels;
    image.bgra.resize(static_cast<size_t>(pixels) * pixels * 4);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = pixels;
    bi.bmiHeader.biHeight = -pixels;  // top down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(nullptr);
    const int lines = info.hbmColor
                          ? GetDIBits(dc, info.hbmColor, 0, pixels, image.bgra.data(), &bi, DIB_RGB_COLORS)
                          : 0;
    ReleaseDC(nullptr, dc);
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (lines != pixels) return {};
    const Bytes png = encodePng(image);
    const fs::path file = folder / (L"notification-" + std::to_wstring(pixels) + L".png");
    if (png.empty()) return {};
    const auto current = readFile(file);
    if ((!current || *current != png) && !writeFileAtomic(file, png.data(), png.size())) return {};
    return file;
}

void setWindowIcons(HWND window) {
    const UINT dpi = GetDpiForWindow(window);
    SendMessageW(window, WM_SETICON, ICON_SMALL,
                 reinterpret_cast<LPARAM>(appIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi))));
    SendMessageW(window, WM_SETICON, ICON_BIG,
                 reinterpret_cast<LPARAM>(appIcon(GetSystemMetricsForDpi(SM_CXICON, dpi))));
}

bool adoptShortcutIdentity() {
    const fs::path link = knownFolder(FOLDERID_Programs) / L"FeliDesk.lnk";
    ComPtr<IShellLinkW> shell;
    ComPtr<IPersistFile> file;
    ComPtr<IPropertyStore> properties;
    std::error_code ec;
    if (!fs::exists(link, ec) ||
        FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell))) ||
        FAILED(shell.As(&file)) || FAILED(file->Load(link.c_str(), STGM_READ)) || FAILED(shell.As(&properties)))
        return false;
    std::wstring target(32768, L'\0');
    if (FAILED(shell->GetPath(target.data(), static_cast<int>(target.size()), nullptr, SLGP_RAWPATH))) return false;
    if (_wcsicmp(target.c_str(), exePath().c_str()) != 0) return false;
    bool adopted = false;
    PROPVARIANT id;
    PropVariantInit(&id);
    if (SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &id)) && id.vt == VT_LPWSTR && id.pwszVal &&
        wcscmp(id.pwszVal, kAppUserModelId) == 0) {
        adopted = SUCCEEDED(SetCurrentProcessExplicitAppUserModelID(kAppUserModelId));
        if (!adopted) FD_WARN("cannot set the application identity");
    }
    PropVariantClear(&id);
    return adopted;
}

}  // namespace fd::ui
