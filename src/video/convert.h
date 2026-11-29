// GPU colour conversion and scaling through the D3D11 video processor.
#pragma once
#include <map>

#include "video/d3d.h"

namespace fd::video {

class Converter {
public:
    explicit Converter(const Device& device);

    // Desktop image (BGRA, full range) -> NV12 (BT.709 limited range), scaled to dst size.
    // rotation is the monitor orientation in degrees.
    void toNv12(ID3D11Texture2D* bgra, ID3D11Texture2D* nv12, int rotation = 0);
    // NV12 -> BGRA, drawing `source` of the frame into `target` of the destination,
    // filling the rest with `background`.
    void toRgb(ID3D11Texture2D* nv12, const RECT& source, ID3D11Texture2D* destination, const RECT& target,
               const float background[4]);

private:
    void ensure(UINT inW, UINT inH, UINT outW, UINT outH, bool toYuv);
    ID3D11VideoProcessorInputView* inputView(ID3D11Texture2D* tex);
    ID3D11VideoProcessorOutputView* outputView(ID3D11Texture2D* tex);

    Device device_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext> context_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    UINT inW_ = 0, inH_ = 0, outW_ = 0, outH_ = 0;
    bool toYuv_ = false;
    // Views hold references to their textures; the caches are cleared whenever sizes change.
    std::map<ID3D11Texture2D*, ComPtr<ID3D11VideoProcessorInputView>> inputs_;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11VideoProcessorOutputView>> outputs_;
};

}  // namespace fd::video
