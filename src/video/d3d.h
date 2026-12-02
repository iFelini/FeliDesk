// Direct3D 11 helpers shared by capture, encoding, decoding and rendering.
#pragma once
#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <string>
#include <vector>

#include "core/util.h"
#include "video/types.h"

namespace fd::video {

struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    LUID adapterLuid{};
    std::string adapterName;
    UINT vendorId = 0;
};

// adapter == nullptr selects the default hardware adapter (WARP if there is none).
Device createDevice(IDXGIAdapter1* adapter = nullptr);

std::vector<MonitorInfo> enumerateMonitors();
// Finds the adapter/output pair driving a monitor.
bool findOutput(const std::wstring& deviceName, ComPtr<IDXGIAdapter1>& adapter, ComPtr<IDXGIOutput1>& output);

ComPtr<ID3D11Texture2D> createTexture(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format,
                                      UINT bindFlags, D3D11_USAGE usage = D3D11_USAGE_DEFAULT,
                                      UINT cpuAccess = 0);

}  // namespace fd::video
