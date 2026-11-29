#include "video/d3d.h"

#include <algorithm>

#include "core/log.h"

namespace fd::video {

Device createDevice(IDXGIAdapter1* adapter) {
    Device d;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d.device, nullptr, &d.context);
    if (FAILED(hr) && !adapter) {
        // virtual machines without a GPU driver
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &d.device, nullptr, &d.context);
    }
    checkHr(hr, "create Direct3D device");
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(d.device.As(&mt))) mt->SetMultithreadProtected(TRUE);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> used;
    if (SUCCEEDED(d.device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&used))) {
        DXGI_ADAPTER_DESC desc{};
        used->GetDesc(&desc);
        d.adapterLuid = desc.AdapterLuid;
        d.adapterName = narrow(desc.Description);
        d.vendorId = desc.VendorId;
        dxgi->SetGPUThreadPriority(2);
    }
    return d;
}

std::vector<MonitorInfo> enumerateMonitors() {
    std::vector<MonitorInfo> list;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
            auto& out = *reinterpret_cast<std::vector<MonitorInfo>*>(param);
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof mi;
            if (!GetMonitorInfoW(monitor, &mi)) return TRUE;
            MonitorInfo m;
            m.device = mi.szDevice;
            m.rect = mi.rcMonitor;
            m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            DEVMODEW mode{};
            mode.dmSize = sizeof mode;
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode))
                m.rotation = static_cast<int>(mode.dmDisplayOrientation) * 90;
            DISPLAY_DEVICEW dd{};
            dd.cb = sizeof dd;
            if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) m.name = narrow(dd.DeviceString);
            out.push_back(std::move(m));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&list));
    // primary monitor first, then left to right
    std::stable_sort(list.begin(), list.end(), [](const MonitorInfo& a, const MonitorInfo& b) {
        if (a.primary != b.primary) return a.primary;
        return a.rect.left < b.rect.left;
    });
    for (size_t i = 0; i < list.size(); ++i) {
        list[i].index = static_cast<int>(i);
        if (list[i].name.empty()) list[i].name = "Monitor " + std::to_string(i + 1);
    }
    return list;
}

bool findOutput(const std::wstring& deviceName, ComPtr<IDXGIAdapter1>& adapter, ComPtr<IDXGIOutput1>& output) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(out->GetDesc(&desc)) && deviceName == desc.DeviceName) {
                if (FAILED(out.As(&output))) return false;
                adapter = ad;
                return true;
            }
        }
    }
    return false;
}

ComPtr<ID3D11Texture2D> createTexture(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format,
                                      UINT bindFlags, D3D11_USAGE usage, UINT cpuAccess) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = usage;
    desc.BindFlags = bindFlags;
    desc.CPUAccessFlags = cpuAccess;
    ComPtr<ID3D11Texture2D> tex;
    checkHr(device->CreateTexture2D(&desc, nullptr, &tex), "create texture");
    return tex;
}

}  // namespace fd::video
