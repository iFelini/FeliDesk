#include "video/nvenc_codec.h"

#include <ffnvcodec/dynlink_loader.h>

#include <cstdlib>
#include <cstring>
#include <mutex>

#include "core/log.h"

namespace fd::video {
namespace {

// The libraries and the CUDA context are made once and kept: making a context takes far longer
// than making an encoder, and an encoder is made anew whenever the size of the picture changes.
struct Driver {
    CudaFunctions* cuda = nullptr;
    NvencFunctions* nvenc = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api{};
    CUcontext context = nullptr;
    bool ready = false;

    Driver() {
        if (cuda_load_functions(&cuda, nullptr) < 0 || nvenc_load_functions(&nvenc, nullptr) < 0) return;
        uint32_t most = 0;
        if (nvenc->NvEncodeAPIGetMaxSupportedVersion(&most) != NV_ENC_SUCCESS ||
            most < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) {
            FD_WARN("NVENC: the NVIDIA driver is too old for this program");
            return;
        }
        api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (nvenc->NvEncodeAPICreateInstance(&api) != NV_ENC_SUCCESS) return;
        CUdevice device = 0;
        if (cuda->cuInit(0) != CUDA_SUCCESS || cuda->cuDeviceGet(&device, 0) != CUDA_SUCCESS ||
            cuda->cuCtxCreate(&context, 0, device) != CUDA_SUCCESS) {
            FD_WARN("NVENC: no NVIDIA card can be used");
            return;
        }
        CUcontext previous = nullptr;
        cuda->cuCtxPopCurrent(&previous);
        ready = true;
    }
};

Driver& driver() {
    static Driver* d = new Driver();  // never taken down: the driver does not like it while the program ends
    return *d;
}

class NvencEncoder : public H264Encoder {
public:
    ~NvencEncoder() override {
        if (!session_) return;
        auto& api = driver().api;
        if (input_) api.nvEncDestroyInputBuffer(session_, input_);
        if (output_) api.nvEncDestroyBitstreamBuffer(session_, output_);
        api.nvEncDestroyEncoder(session_);
    }

    bool open(const CpuEncoderConfig& c) {
        auto& d = driver();
        auto& api = d.api;
        width_ = c.width & ~1;
        height_ = c.height & ~1;
        fps_ = c.fps > 0 ? c.fps : 60;

        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
        open.device = d.context;
        open.apiVersion = NVENCAPI_VERSION;
        if (api.nvEncOpenEncodeSessionEx(&open, &session_) != NV_ENC_SUCCESS) return failed("opening a session");

        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        if (api.nvEncGetEncodePresetConfigEx(session_, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P3_GUID,
                                             NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset) != NV_ENC_SUCCESS)
            return failed("reading the preset");
        config_ = preset.presetCfg;
        config_.profileGUID = NV_ENC_H264_PROFILE_BASELINE_GUID;  // what every decoder can show
        config_.gopLength = NVENC_INFINITE_GOPLENGTH;             // key frames only on request
        config_.frameIntervalP = 1;                               // no frame waits for a later one
        config_.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config_.rcParams.enableLookahead = 0;
        config_.rcParams.zeroReorderDelay = 1;
        auto& h = config_.encodeCodecConfig.h264Config;
        h.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        h.repeatSPSPPS = 1;
        h.sliceMode = 3;  // one slice: one lost packet must not damage a part of a frame only
        h.sliceModeData = 1;
        // the colours of bgraToI420: BT.709, limited range
        auto& vui = h.h264VUIParameters;
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        rate(c.bitrate);

        init_ = {};
        init_.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init_.encodeGUID = NV_ENC_CODEC_H264_GUID;
        init_.presetGUID = NV_ENC_PRESET_P3_GUID;
        init_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init_.encodeWidth = init_.darWidth = width_;
        init_.encodeHeight = init_.darHeight = height_;
        init_.frameRateNum = fps_;
        init_.frameRateDen = 1;
        init_.enablePTD = 1;
        init_.encodeConfig = &config_;
        if (api.nvEncInitializeEncoder(session_, &init_) != NV_ENC_SUCCESS) return failed("starting the encoder");

        NV_ENC_CREATE_INPUT_BUFFER in{};
        in.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
        in.width = width_;
        in.height = height_;
        in.bufferFmt = NV_ENC_BUFFER_FORMAT_IYUV;
        if (api.nvEncCreateInputBuffer(session_, &in) != NV_ENC_SUCCESS) return failed("making the input buffer");
        input_ = in.inputBuffer;
        NV_ENC_CREATE_BITSTREAM_BUFFER out{};
        out.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (api.nvEncCreateBitstreamBuffer(session_, &out) != NV_ENC_SUCCESS) return failed("making the output buffer");
        output_ = out.bitstreamBuffer;
        return true;
    }

    bool encode(const Image& i420, uint64_t timestampUs, bool forceKeyFrame, std::vector<CpuEncodedFrame>& out) override {
        if (i420.width != static_cast<int>(width_) || i420.height != static_cast<int>(height_)) return false;
        auto& api = driver().api;
        NV_ENC_LOCK_INPUT_BUFFER lock{};
        lock.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
        lock.inputBuffer = input_;
        if (api.nvEncLockInputBuffer(session_, &lock) != NV_ENC_SUCCESS) return failed("filling the input buffer");
        // IYUV: the Y plane, then U, then V, the last two with half the pitch
        auto* to = static_cast<uint8_t*>(lock.bufferDataPtr);
        for (int plane = 0; plane < 3; ++plane) {
            const size_t row = plane ? width_ / 2 : width_;
            const size_t pitch = plane ? lock.pitch / 2 : lock.pitch;
            const uint32_t rows = plane ? height_ / 2 : height_;
            for (uint32_t y = 0; y < rows; ++y, to += pitch)
                std::memcpy(to, i420.plane[plane].data() + static_cast<size_t>(y) * i420.stride[plane], row);
        }
        api.nvEncUnlockInputBuffer(session_, input_);

        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer = input_;
        pic.bufferFmt = NV_ENC_BUFFER_FORMAT_IYUV;
        pic.inputWidth = width_;
        pic.inputHeight = height_;
        pic.inputPitch = lock.pitch;
        pic.outputBitstream = output_;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.inputTimeStamp = timestampUs;
        if (forceKeyFrame) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        if (api.nvEncEncodePicture(session_, &pic) != NV_ENC_SUCCESS) return failed("encoding a picture");

        NV_ENC_LOCK_BITSTREAM bits{};
        bits.version = NV_ENC_LOCK_BITSTREAM_VER;
        bits.outputBitstream = output_;
        if (api.nvEncLockBitstream(session_, &bits) != NV_ENC_SUCCESS) return failed("reading a picture");
        CpuEncodedFrame frame;
        const auto* data = static_cast<const uint8_t*>(bits.bitstreamBufferPtr);
        frame.data.assign(data, data + bits.bitstreamSizeInBytes);
        frame.keyFrame = bits.pictureType == NV_ENC_PIC_TYPE_IDR;
        frame.timestampUs = timestampUs;
        api.nvEncUnlockBitstream(session_, output_);
        if (!frame.data.empty()) out.push_back(std::move(frame));
        return true;
    }

    void setBitrate(int bitsPerSecond) override {
        rate(bitsPerSecond);
        NV_ENC_RECONFIGURE_PARAMS again{};
        again.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        again.reInitEncodeParams = init_;
        again.reInitEncodeParams.encodeConfig = &config_;
        if (driver().api.nvEncReconfigureEncoder(session_, &again) != NV_ENC_SUCCESS) failed("changing the bitrate");
    }

    const std::string& name() const override { return name_; }
    bool hardware() const override { return true; }

private:
    // Room for two pictures' worth of data: enough for a key frame to be readable, little enough
    // not to leave a queue on the line.
    void rate(int bitsPerSecond) {
        auto& rc = config_.rcParams;
        rc.averageBitRate = rc.maxBitRate = static_cast<uint32_t>(bitsPerSecond);
        rc.vbvBufferSize = rc.vbvInitialDelay = static_cast<uint32_t>(bitsPerSecond / fps_ * 2);
    }
    static bool failed(const char* what) {
        FD_WARN("NVENC: {} failed", what);
        return false;
    }

    void* session_ = nullptr;
    void* input_ = nullptr;
    void* output_ = nullptr;
    uint32_t width_ = 0, height_ = 0, fps_ = 60;
    NV_ENC_CONFIG config_{};
    NV_ENC_INITIALIZE_PARAMS init_{};
    std::string name_ = "NVENC (NVIDIA)";
};

}  // namespace

std::unique_ptr<H264Encoder> createNvencEncoder(const CpuEncoderConfig& config) {
    if (std::getenv("FELIDESK_SOFTWARE_ENCODER")) return nullptr;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (!driver().ready) return nullptr;
    auto encoder = std::make_unique<NvencEncoder>();
    if (!encoder->open(config)) return nullptr;
    return encoder;
}

}  // namespace fd::video
