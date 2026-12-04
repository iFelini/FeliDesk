#include "video/encoder.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

#include "core/log.h"
#include "video/mf_util.h"

namespace fd::video {
namespace {

GUID subtypeFor(Codec c) { return c == Codec::Hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264; }

// Collects events from an asynchronous (hardware) transform.
class EventQueue : public IMFAsyncCallback {
public:
    explicit EventQueue(ComPtr<IMFMediaEventGenerator> source) : source_(std::move(source)) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback)) {
            *out = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG n = InterlockedDecrement(&refs_);
        if (!n) delete this;
        return n;
    }
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult* result) override {
        std::lock_guard lock(mutex_);
        if (!source_) return S_OK;
        ComPtr<IMFMediaEvent> event;
        MediaEventType type = MEError;
        if (SUCCEEDED(source_->EndGetEvent(result, &event))) event->GetType(&type);
        events_.push_back(type);
        if (type != MEError) source_->BeginGetEvent(this, nullptr);
        cv_.notify_all();
        return S_OK;
    }
    void start() { source_->BeginGetEvent(this, nullptr); }
    void shutdown() {
        std::lock_guard lock(mutex_);
        source_.Reset();
    }
    bool pop(MediaEventType& type, unsigned timeoutMs) {
        std::unique_lock lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return !events_.empty(); })) return false;
        type = events_.front();
        events_.pop_front();
        return true;
    }

private:
    virtual ~EventQueue() = default;
    LONG refs_ = 1;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<MediaEventType> events_;
    ComPtr<IMFMediaEventGenerator> source_;
};

bool containsParameterSets(const Bytes& d, Codec codec) {
    const size_t limit = std::min<size_t>(d.size(), 512);
    for (size_t i = 0; i + 4 < limit; ++i) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            const int type = codec == Codec::Hevc ? (d[i + 3] >> 1) & 0x3F : d[i + 3] & 0x1F;
            if (codec == Codec::Hevc ? type == 33 : type == 7) return true;  // SPS
        }
    }
    return false;
}

class MfEncoder final : public VideoEncoder {
public:
    MfEncoder(const Device& device, const EncoderConfig& config, ComPtr<IMFTransform> transform, bool hardware,
              std::string name)
        : device_(device), config_(config), mft_(std::move(transform)), hardware_(hardware), name_(std::move(name)) {
        configure();
    }

    ~MfEncoder() override {
        if (!mft_) return;
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        if (events_) events_->shutdown();
        ComPtr<IMFShutdown> shutdown;
        if (SUCCEEDED(mft_.As(&shutdown))) shutdown->Shutdown();
    }

    const std::string& name() const override { return name_; }
    bool hardware() const override { return hardware_; }

    void setBitrate(int bps) override {
        if (!codec_ || bps == config_.bitrate) return;
        config_.bitrate = bps;
        set(CODECAPI_AVEncCommonMeanBitRate, static_cast<UINT32>(bps));
        set(CODECAPI_AVEncCommonMaxBitRate, static_cast<UINT32>(bps + bps / 4));
    }

    bool encode(ID3D11Texture2D* nv12, uint64_t ts, bool forceKey, std::vector<EncodedFrame>& out) override {
        if (forceKey) set(CODECAPI_AVEncVideoForceKeyFrame, 1u);
        ComPtr<IMFSample> sample = wrap(nv12);
        if (!sample) return false;
        sample->SetSampleTime(static_cast<LONGLONG>(ts) * 10);
        sample->SetSampleDuration(10'000'000 / config_.fps);
        if (forceKey) sample->SetUINT32(MFSampleExtension_VideoEncodePictureType, eAVEncH264PictureType_IDR);
        return hardware_ ? encodeAsync(sample.Get(), out) : encodeSync(sample.Get(), out);
    }

private:
    void set(const GUID& key, UINT32 value) {
        if (!codec_) return;
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = value;
        codec_->SetValue(&key, &v);
    }
    void setBool(const GUID& key, bool value) {
        if (!codec_) return;
        VARIANT v{};
        v.vt = VT_BOOL;
        v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
        codec_->SetValue(&key, &v);
    }

    void configure() {
        ComPtr<IMFAttributes> attributes;
        if (hardware_) {
            checkHr(mft_->GetAttributes(&attributes), "encoder attributes");
            attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            checkHr(MFCreateDXGIDeviceManager(&resetToken_, &manager_), "device manager");
            checkHr(manager_->ResetDevice(device_.device.Get(), resetToken_), "reset device manager");
            checkHr(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get())),
                    "attach GPU to encoder");
        }
        mft_.As(&codec_);
        if (SUCCEEDED(mft_->GetAttributes(&attributes))) attributes->SetUINT32(MF_LOW_LATENCY, TRUE);

        DWORD inId = 0, outId = 0;
        if (SUCCEEDED(mft_->GetStreamIDs(1, &inId, 1, &outId))) {
            inId_ = inId;
            outId_ = outId;
        }
        set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        set(CODECAPI_AVEncCommonMeanBitRate, static_cast<UINT32>(config_.bitrate));
        // Key frames are produced on demand; a long GOP avoids periodic bandwidth spikes. Before the
        // media types: told later, the encoders keep their own spacing, a key frame every second.
        set(CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(config_.fps * 60));

        ComPtr<IMFMediaType> output;
        checkHr(MFCreateMediaType(&output), "media type");
        output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        output->SetGUID(MF_MT_SUBTYPE, subtypeFor(config_.codec));
        output->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(config_.bitrate));
        output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, config_.width, config_.height);
        MFSetAttributeRatio(output.Get(), MF_MT_FRAME_RATE, config_.fps, 1);
        MFSetAttributeRatio(output.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (config_.codec == Codec::H264)
            output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        output->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        output->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        output->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        output->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        checkHr(mft_->SetOutputType(outId_, output.Get(), 0), "encoder output format");

        ComPtr<IMFMediaType> input;
        checkHr(MFCreateMediaType(&input), "media type");
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, config_.width, config_.height);
        MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, config_.fps, 1);
        MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        checkHr(mft_->SetInputType(inId_, input.Get(), 0), "encoder input format");

        setBool(CODECAPI_AVLowLatencyMode, true);
        set(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        set(CODECAPI_AVEncCommonMaxBitRate, static_cast<UINT32>(config_.bitrate + config_.bitrate / 4));
        // above 60 frames per second there is half the time per frame: favour speed
        set(CODECAPI_AVEncCommonQualityVsSpeed, config_.fps > 60 ? 0u : 33u);
        if (hardware_) {
            ComPtr<IMFMediaEventGenerator> generator;
            checkHr(mft_.As(&generator), "encoder events");
            events_.Attach(new EventQueue(generator));
        }
        checkHr(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "begin streaming");
        checkHr(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "start of stream");
        if (events_) events_->start();
    }

    ComPtr<IMFSample> wrap(ID3D11Texture2D* nv12) {
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(MFCreateSample(&sample))) return nullptr;
        if (hardware_) {
            if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12, 0, FALSE, &buffer))) return nullptr;
            ComPtr<IMF2DBuffer> two;
            DWORD length = 0;
            if (SUCCEEDED(buffer.As(&two)) && SUCCEEDED(two->GetContiguousLength(&length)))
                buffer->SetCurrentLength(length);
        } else {
            // software path: read the texture back into system memory
            if (!staging_)
                staging_ = createTexture(device_.device.Get(), config_.width, config_.height, DXGI_FORMAT_NV12, 0,
                                         D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
            device_.context->CopyResource(staging_.Get(), nv12);
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(device_.context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) return nullptr;
            const DWORD w = static_cast<DWORD>(config_.width), h = static_cast<DWORD>(config_.height);
            const DWORD size = w * h * 3 / 2;
            BYTE* dst = nullptr;
            if (SUCCEEDED(MFCreateAlignedMemoryBuffer(size, MF_16_BYTE_ALIGNMENT, &buffer)) &&
                SUCCEEDED(buffer->Lock(&dst, nullptr, nullptr))) {
                auto src = static_cast<const BYTE*>(map.pData);
                MFCopyImage(dst, w, src, map.RowPitch, w, h);
                MFCopyImage(dst + static_cast<size_t>(w) * h, w, src + static_cast<size_t>(map.RowPitch) * h,
                            map.RowPitch, w, h / 2);
                buffer->Unlock();
                buffer->SetCurrentLength(size);
            }
            device_.context->Unmap(staging_.Get(), 0);
            if (!buffer) return nullptr;
        }
        sample->AddBuffer(buffer.Get());
        return sample;
    }

    bool encodeAsync(IMFSample* sample, std::vector<EncodedFrame>& out) {
        MediaEventType type{};
        // wait until the transform asks for input
        const uint64_t start = steadyMs();
        while (needInput_ == 0) {
            if (!events_->pop(type, 100)) {
                if (steadyMs() - start > 1000) return false;
                continue;
            }
            if (type == METransformNeedInput)
                ++needInput_;
            else if (type == METransformHaveOutput) {
                if (!drainOne(out)) return false;
            } else if (type == MEError)
                return false;
        }
        --needInput_;
        if (FAILED(mft_->ProcessInput(inId_, sample, 0))) return false;
        ++inFlight_;
        // Low latency encoders emit the frame within a few milliseconds: collect it now.
        const uint64_t submitted = steadyMs();
        while (inFlight_ > 0 && steadyMs() - submitted < 40) {
            if (!events_->pop(type, 5)) continue;
            if (type == METransformNeedInput)
                ++needInput_;
            else if (type == METransformHaveOutput) {
                if (!drainOne(out)) return false;
            } else if (type == MEError)
                return false;
        }
        return inFlight_ < 8;
    }

    bool encodeSync(IMFSample* sample, std::vector<EncodedFrame>& out) {
        HRESULT hr = mft_->ProcessInput(inId_, sample, 0);
        if (FAILED(hr) && hr != MF_E_NOTACCEPTING) return false;
        while (true) {
            const size_t before = out.size();
            if (!drainOne(out)) return false;
            if (out.size() == before) break;
        }
        return true;
    }

    bool drainOne(std::vector<EncodedFrame>& out) {
        MFT_OUTPUT_STREAM_INFO info{};
        if (FAILED(mft_->GetOutputStreamInfo(outId_, &info))) return false;
        MFT_OUTPUT_DATA_BUFFER data{};
        data.dwStreamID = outId_;
        ComPtr<IMFSample> own;
        const bool provides = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                               MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        if (!provides) {
            ComPtr<IMFMediaBuffer> buffer;
            const DWORD size = std::max<DWORD>(info.cbSize, static_cast<DWORD>(config_.width) * config_.height);
            if (FAILED(MFCreateSample(&own)) || FAILED(MFCreateMemoryBuffer(size, &buffer))) return false;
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
            ComPtr<IMFMediaType> type;
            if (FAILED(mft_->GetOutputAvailableType(outId_, 0, &type))) return false;
            return SUCCEEDED(mft_->SetOutputType(outId_, type.Get(), 0));
        }
        if (FAILED(hr) || !result) {
            FD_WARN("encoder output failed: {}", hrText(hr));
            return false;
        }
        if (inFlight_ > 0) --inFlight_;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(result->ConvertToContiguousBuffer(&buffer))) return false;
        BYTE* bytes = nullptr;
        DWORD length = 0;
        if (FAILED(buffer->Lock(&bytes, nullptr, &length))) return false;
        EncodedFrame frame;
        frame.data.assign(bytes, bytes + length);
        buffer->Unlock();
        UINT32 clean = 0;
        frame.keyFrame = SUCCEEDED(result->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean;
        LONGLONG time = 0;
        result->GetSampleTime(&time);
        frame.timestampUs = static_cast<uint64_t>(time / 10);
        if (frame.keyFrame && !containsParameterSets(frame.data, config_.codec)) {
            // some encoders publish SPS/PPS only in the media type
            ComPtr<IMFMediaType> type;
            UINT32 size = 0;
            if (SUCCEEDED(mft_->GetOutputCurrentType(outId_, &type)) &&
                SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size > 0) {
                Bytes header(size);
                type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, nullptr);
                frame.data.insert(frame.data.begin(), header.begin(), header.end());
            }
        }
        if (!frame.data.empty()) out.push_back(std::move(frame));
        return true;
    }

    Device device_;
    EncoderConfig config_;
    ComPtr<IMFTransform> mft_;
    ComPtr<ICodecAPI> codec_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<EventQueue> events_;
    ComPtr<ID3D11Texture2D> staging_;
    UINT resetToken_ = 0;
    DWORD inId_ = 0, outId_ = 0;
    int needInput_ = 0;
    int inFlight_ = 0;
    bool hardware_;
    std::string name_;
};

struct ActivateList {
    IMFActivate** items = nullptr;
    UINT32 count = 0;
    ~ActivateList() {
        for (UINT32 i = 0; i < count; ++i) items[i]->Release();
        CoTaskMemFree(items);
    }
};

void enumerateHardware(const Device& device, Codec codec, ActivateList& list) {
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, subtypeFor(codec)};
    ComPtr<IMFAttributes> attributes;
    MFCreateAttributes(&attributes, 1);
    attributes->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&device.adapterLuid),
                        sizeof(device.adapterLuid));
    MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out,
             attributes.Get(), &list.items, &list.count);
}

std::string activateName(IMFActivate* a) {
    wchar_t name[256] = L"";
    UINT32 n = 0;
    a->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, &n);
    return narrow(name);
}

}  // namespace

std::unique_ptr<VideoEncoder> VideoEncoder::create(const Device& device, const EncoderConfig& config) {
    startMediaFoundation();
    if (config.allowHardware) {
        ActivateList list;
        enumerateHardware(device, config.codec, list);
        for (UINT32 i = 0; i < list.count; ++i) {
            const std::string name = activateName(list.items[i]);
            try {
                ComPtr<IMFTransform> mft;
                checkHr(list.items[i]->ActivateObject(IID_PPV_ARGS(&mft)), "activate encoder");
                return std::make_unique<MfEncoder>(device, config, mft, true, name);
            } catch (const std::exception& e) {
                FD_WARN("hardware encoder '{}' unusable: {}", name, e.what());
                list.items[i]->ShutdownObject();
            }
        }
    }
    if (config.codec != Codec::H264) throw std::runtime_error("no hardware encoder for this codec");
    ComPtr<IMFTransform> mft;
    checkHr(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)),
            "create software H.264 encoder");
    return std::make_unique<MfEncoder>(device, config, mft, false, "Microsoft H.264 (software)");
}

std::vector<std::string> listHardwareEncoders(const Device& device, Codec codec) {
    startMediaFoundation();
    ActivateList list;
    enumerateHardware(device, codec, list);
    std::vector<std::string> names;
    for (UINT32 i = 0; i < list.count; ++i) names.push_back(activateName(list.items[i]));
    return names;
}

}  // namespace fd::video
