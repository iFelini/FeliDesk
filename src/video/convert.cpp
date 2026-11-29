#include "video/convert.h"

namespace fd::video {

Converter::Converter(const Device& device) : device_(device) {
    checkHr(device_.device.As(&video_), "video device");
    checkHr(device_.context.As(&context_), "video context");
}

void Converter::ensure(UINT inW, UINT inH, UINT outW, UINT outH, bool toYuv) {
    if (processor_ && inW == inW_ && inH == inH_ && outW == outW_ && outH == outH_ && toYuv == toYuv_) return;
    inputs_.clear();
    outputs_.clear();
    processor_.Reset();
    enumerator_.Reset();
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = inW;
    desc.InputHeight = inH;
    desc.OutputWidth = outW;
    desc.OutputHeight = outH;
    desc.InputFrameRate = {60, 1};
    desc.OutputFrameRate = {60, 1};
    desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    checkHr(video_->CreateVideoProcessorEnumerator(&desc, &enumerator_), "video processor enumerator");
    checkHr(video_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_), "video processor");

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{};
    rgb.RGB_Range = 0;  // full
    rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE yuv{};
    yuv.YCbCr_Matrix = 1;  // BT.709
    yuv.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    context_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, toYuv ? &rgb : &yuv);
    context_->VideoProcessorSetOutputColorSpace(processor_.Get(), toYuv ? &yuv : &rgb);
    context_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    // no vendor "enhancements" on screen content
    context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    inW_ = inW;
    inH_ = inH;
    outW_ = outW;
    outH_ = outH;
    toYuv_ = toYuv;
}

ID3D11VideoProcessorInputView* Converter::inputView(ID3D11Texture2D* tex) {
    auto& view = inputs_[tex];
    if (!view) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC d{};
        d.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        checkHr(video_->CreateVideoProcessorInputView(tex, enumerator_.Get(), &d, &view), "input view");
    }
    return view.Get();
}

ID3D11VideoProcessorOutputView* Converter::outputView(ID3D11Texture2D* tex) {
    auto& view = outputs_[tex];
    if (!view) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC d{};
        d.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        checkHr(video_->CreateVideoProcessorOutputView(tex, enumerator_.Get(), &d, &view), "output view");
    }
    return view.Get();
}

void Converter::toNv12(ID3D11Texture2D* bgra, ID3D11Texture2D* nv12, int rotation) {
    D3D11_TEXTURE2D_DESC in{}, out{};
    bgra->GetDesc(&in);
    nv12->GetDesc(&out);
    ensure(in.Width, in.Height, out.Width, out.Height, true);
    const D3D11_VIDEO_PROCESSOR_ROTATION r = rotation == 90    ? D3D11_VIDEO_PROCESSOR_ROTATION_90
                                             : rotation == 180 ? D3D11_VIDEO_PROCESSOR_ROTATION_180
                                             : rotation == 270 ? D3D11_VIDEO_PROCESSOR_ROTATION_270
                                                               : D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY;
    context_->VideoProcessorSetStreamRotation(processor_.Get(), 0, rotation != 0, r);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView(bgra);
    checkHr(context_->VideoProcessorBlt(processor_.Get(), outputView(nv12), 0, 1, &stream), "convert to NV12");
}

void Converter::toRgb(ID3D11Texture2D* nv12, const RECT& source, ID3D11Texture2D* destination, const RECT& target,
                      const float background[4]) {
    D3D11_TEXTURE2D_DESC in{}, out{};
    nv12->GetDesc(&in);
    destination->GetDesc(&out);
    ensure(in.Width, in.Height, out.Width, out.Height, false);
    context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &source);
    context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &target);
    D3D11_VIDEO_COLOR color{};
    color.RGBA = {background[0], background[1], background[2], background[3]};
    context_->VideoProcessorSetOutputBackgroundColor(processor_.Get(), FALSE, &color);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView(nv12);
    HRESULT hr = context_->VideoProcessorBlt(processor_.Get(), outputView(destination), 0, 1, &stream);
    // the destination is usually a swap chain buffer: do not keep it referenced
    outputs_.erase(destination);
    checkHr(hr, "convert to RGB");
}

}  // namespace fd::video
