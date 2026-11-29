#include "ui/shortcuts.h"

#include <objbase.h>
#include <propvarutil.h>
#include <shlobj.h>

#include <propkey.h>  // needs the shell headers above

#include "ui/app_icon.h"

namespace fd::ui {
namespace {

struct Link {
    ComPtr<IShellLinkW> shell;
    ComPtr<IPersistFile> file;
    bool open(const fs::path* existing) {
        return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell))) &&
               SUCCEEDED(shell.As(&file)) &&
               (!existing || SUCCEEDED(file->Load(existing->c_str(), STGM_READWRITE)));
    }
};

}  // namespace

bool createShortcut(const fs::path& link, const fs::path& target, const fs::path& icon) {
    Link l;
    if (!l.open(nullptr) || FAILED(l.shell->SetPath(target.c_str())) ||
        FAILED(l.shell->SetWorkingDirectory(target.parent_path().c_str())) ||
        FAILED(l.shell->SetDescription(L"FeliDesk")) || FAILED(l.shell->SetIconLocation(icon.c_str(), 0)))
        return false;
    // same identity as the running program: one taskbar button, one name in notifications
    ComPtr<IPropertyStore> properties;
    PROPVARIANT id;
    if (SUCCEEDED(l.shell.As(&properties)) && SUCCEEDED(InitPropVariantFromString(kAppUserModelId, &id))) {
        if (SUCCEEDED(properties->SetValue(PKEY_AppUserModel_ID, id))) properties->Commit();
        PropVariantClear(&id);
    }
    return SUCCEEDED(l.file->Save(link.c_str(), TRUE));
}

bool refreshShortcutIcon(const fs::path& link, const fs::path& target, const fs::path& icon) {
    Link l;
    std::wstring current(32768, L'\0');
    if (!l.open(&link) ||
        FAILED(l.shell->GetPath(current.data(), static_cast<int>(current.size()), nullptr, SLGP_RAWPATH)) ||
        _wcsicmp(current.c_str(), target.c_str()) != 0)
        return false;
    return SUCCEEDED(l.shell->SetIconLocation(icon.c_str(), 0)) && SUCCEEDED(l.file->Save(link.c_str(), TRUE));
}

fs::path shortcutIcon(const fs::path& link) {
    Link l;
    std::wstring path(32768, L'\0');
    int index = 0;
    if (!l.open(&link) || FAILED(l.shell->GetIconLocation(path.data(), static_cast<int>(path.size()), &index)))
        return {};
    return fs::path(path.c_str());
}

void refreshShellIcons(const std::vector<fs::path>& changed) {
    for (const auto& file : changed) SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, file.c_str(), nullptr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

}  // namespace fd::ui
