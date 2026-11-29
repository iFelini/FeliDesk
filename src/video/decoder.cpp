#include "video/decoder.h"

#include <algorithm>

#include "core/log.h"
#include "video/mf_util.h"

namespace fd::video {
namespace {

ComPtr<IMFTransform> createDecoderTransform(Codec codec) {
    ComPtr<IMFTransform> mft;
    if (codec == Codec::H264) {
        CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft));
        return mft;
    }
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_HEVC};
    IMFActivate** list = nullptr;
    UINT32 count = 0;
    MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &list,
              &count);
    for (UINT32 i = 0; i < count; ++i) {
        if (!mft) list[i]->ActivateObject(IID_PPV_ARGS(&mft));
        list[i]->Release();
    }
    CoTaskMemFree(list);
    return mft;
}

class MfDecoder final : public VideoDecoder {
public:
    MfDecoder(const Device& device, Codec codec, int width, int height) : device_(device) {
        mft_ = createDecoderTransform(codec);
        if (!mft_) throw std::runtime_error("no video decoder available");
        ComPtr<IMFAttributes> attributes;
        if (SUCCEEDED(mft_->GetAttributes(&attributes))) {
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
            attributes->SetUINT32(CODECAPI_AVDecVideoAcceleration_H264, TRUE);
            UINT32 aware = 0;
            if (SUCCEEDED(attributes->GetUINT32(MF_SA_D3D11_AWARE, &aware)) && aware) {
                UINT token = 0;
                if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager_)) &&
                    SUCCEEDED(manager_->ResetDevice(device_.device.Get(), token)) &&
                    SUCCEEDED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                                   reinterpret_cast<ULONG_PTR>(manager_.Get()))))
                    hardware_ = true;
                else
                    manager_.Reset();
            }
        }
        ComPtr<IMFMediaType> input;
        checkHr(MFCreateMediaType(&input), "media type");
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, codec == Codec::Hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (width > 0 && height > 0) MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height);
        checkHr(mft_->SetInputType(0, input.Get(), 0), "decoder input format");
        negotiateOutput();
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    }

    bool hardware() const override { return hardware_; }

    bool decode(const uint8_t* data, size_t size, uint64_t ts,
                const std::function<void(const DecodedImage&)>& output) override {
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* dst = nullptr;
        if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &buffer)) ||
            FAILED(buffer->Lock(&dst, nullptr, nullptr)))
            return false;
        memcpy(dst, data, size);
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(size));
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(static_cast<LONGLONG>(ts) * 10);
        for (int attempt = 0; attempt < 4; ++attempt) {
            HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
            if (hr == MF_E_NOTACCEPTING) {
                if (!drain(output)) return false;
                continue;
            }
            if (FAILED(hr)) {
                FD_WARN("decoder rejected input: {}", hrText(hr));
                return false;
            }
            return drain(output);
        }
        return false;
    }

private:
    void negotiateOutput() {
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> type;
            if (FAILED(mft_->GetOutputAvailableType(0, i, &type))) break;
            GUID sub{};
            type->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub != MFVideoFormat_NV12) continue;
            checkHr(mft_->SetOutputType(0, type.Get(), 0), "decoder output format");
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            codedW_ = w;
            codedH_ = h;
            visible_ = {0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area,
                                        nullptr))) {
                visible_.left = area.OffsetX.value;
                visible_.top = area.OffsetY.value;
                visible_.right = visible_.left + area.Area.cx;
                visible_.bottom = visible_.top + area.Area.cy;
            }
            UINT32 stride = 0;
            stride_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? stride : w;
            upload_.Reset();
            return;
        }
    }

    bool drain(const std::function<void(const DecodedImage&)>& output) {
        while (true) {
            MFT_OUTPUT_STREAM_INFO info{};
            if (FAILED(mft_->GetOutputStreamInfo(0, &info))) return false;
            MFT_OUTPUT_DATA_BUFFER data{};
            ComPtr<IMFSample> own;
            const bool provides = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                                   MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            if (!provides) {
                ComPtr<IMFMediaBuffer> buffer;
                const DWORD size = std::max<DWORD>(info.cbSize, 1920 * 1088 * 3 / 2);
                if (FAILED(MFCreateSample(&own)) ||
                    FAILED(MFCreateAlignedMemoryBuffer(size, MF_16_BYTE_ALIGNMENT, &buffer)))
                    return false;
                own->AddBuffer(buffer.Get());
                data.pSample = own.Get();
            }
            DWORD status = 0;
            HRESULT hr = mft_->ProcessOutput(0, 1, &data, &status);
            ComPtr<IMFSample> result;
            if (provides)
                result.Attach(data.pSample);
            else
                result = own;
            if (data.pEvents) data.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                try {
                    negotiateOutput();
                } catch (const std::exception& e) {
                    FD_WARN("{}", e.what());
                    return false;
                }
                continue;
            }
            if (FAILED(hr) || !result) {
                FD_WARN("decoder output failed: {}", hrText(hr));
                return false;
            }
            deliver(result.Get(), output);
        }
    }

    void deliver(IMFSample* sample, const std::function<void(const DecodedImage&)>& output) {
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->GetBufferByIndex(0, &buffer))) return;
        LONGLONG time = 0;
        sample->GetSampleTime(&time);
        DecodedImage image{};
        image.visible = visible_;
        image.timestampUs = static_cast<uint64_t>(time / 10);
        ComPtr<IMFDXGIBuffer> dxgi;
        ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(buffer.As(&dxgi)) && SUCCEEDED(dxgi->GetResource(IID_PPV_ARGS(&texture)))) {
            dxgi->GetSubresourceIndex(&image.subresource);
            image.texture = texture.Get();
            output(image);
            return;
        }
        // software decoding: upload the planes to a texture
        hardware_ = false;
        ComPtr<IMFMediaBuffer> contiguous;
        if (FAILED(sample->ConvertToContiguousBuffer(&contiguous))) return;
        BYTE* bytes = nullptr;
        DWORD length = 0;
        if (FAILED(contiguous->Lock(&bytes, nullptr, &length))) return;
        const size_t needed = static_cast<size_t>(stride_) * codedH_ * 3 / 2;
        if (length >= needed && codedW_ && codedH_) {
            if (!upload_)
                upload_ = createTexture(device_.device.Get(), codedW_, codedH_, DXGI_FORMAT_NV12,
                                        D3D11_BIND_SHADER_RESOURCE);
            device_.context->UpdateSubresource(upload_.Get(), 0, nullptr, bytes, stride_, 0);
        }
        contiguous->Unlock();
        if (!upload_) return;
        image.texture = upload_.Get();
        image.subresource = 0;
        output(image);
    }

    Device device_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<ID3D11Texture2D> upload_;
    RECT visible_{};
    UINT codedW_ = 0, codedH_ = 0, stride_ = 0;
    bool hardware_ = false;
};

}  // namespace

std::unique_ptr<VideoDecoder> VideoDecoder::create(const Device& device, Codec codec, int width, int height) {
    startMediaFoundation();
    return std::make_unique<MfDecoder>(device, codec, width, height);
}

bool VideoDecoder::supports(Codec codec) {
    startMediaFoundation();
    return createDecoderTransform(codec) != nullptr;
}

}  // namespace fd::video
