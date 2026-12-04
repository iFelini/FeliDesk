#include "video/openh264_codec.h"

#include <wels/codec_api.h>
#include <wels/codec_app_def.h>

#include <cstring>

#include "core/log.h"

namespace fd::video {

struct CpuH264Encoder::Impl {
    ISVCEncoder* encoder = nullptr;
    int width = 0, height = 0;
};

std::unique_ptr<CpuH264Encoder> CpuH264Encoder::create(const CpuEncoderConfig& config) {
    ISVCEncoder* enc = nullptr;
    if (WelsCreateSVCEncoder(&enc) != 0 || !enc) return nullptr;
    SEncParamExt p;
    enc->GetDefaultParams(&p);
    p.iUsageType = SCREEN_CONTENT_REAL_TIME;
    p.iPicWidth = config.width & ~1;
    p.iPicHeight = config.height & ~1;
    p.iTargetBitrate = config.bitrate;
    p.iMaxBitrate = config.bitrate * 3 / 2;
    p.iRCMode = RC_BITRATE_MODE;
    p.fMaxFrameRate = static_cast<float>(config.fps);
    p.iTemporalLayerNum = 1;
    p.iSpatialLayerNum = 1;
    p.uiIntraPeriod = 0;  // key frames only on request, the receiver asks for them after a loss
    p.bEnableFrameSkip = true;  // without it OpenH264 does not keep to the bitrate
    p.bEnableDenoise = false;
    p.bEnableBackgroundDetection = false;
    p.bEnableAdaptiveQuant = false;
    p.bEnableSceneChangeDetect = true;
    p.iComplexityMode = LOW_COMPLEXITY;
    p.iMultipleThreadIdc = 1;  // slices are not used: one packet loss must not damage a part of a frame only
    p.sSpatialLayers[0].iVideoWidth = p.iPicWidth;
    p.sSpatialLayers[0].iVideoHeight = p.iPicHeight;
    p.sSpatialLayers[0].fFrameRate = static_cast<float>(config.fps);
    p.sSpatialLayers[0].iSpatialBitrate = config.bitrate;
    p.sSpatialLayers[0].iMaxSpatialBitrate = config.bitrate * 3 / 2;
    p.sSpatialLayers[0].uiProfileIdc = PRO_BASELINE;  // what every decoder can show
    p.sSpatialLayers[0].sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
    if (enc->InitializeExt(&p) != 0) {
        WelsDestroySVCEncoder(enc);
        return nullptr;
    }
    int format = videoFormatI420;
    enc->SetOption(ENCODER_OPTION_DATAFORMAT, &format);
    int quiet = WELS_LOG_QUIET;  // what matters is reported by the return values
    enc->SetOption(ENCODER_OPTION_TRACE_LEVEL, &quiet);
    std::unique_ptr<CpuH264Encoder> out(new CpuH264Encoder());
    out->impl_ = std::make_unique<Impl>();
    out->impl_->encoder = enc;
    out->impl_->width = p.iPicWidth;
    out->impl_->height = p.iPicHeight;
    return out;
}

CpuH264Encoder::~CpuH264Encoder() {
    if (impl_ && impl_->encoder) {
        impl_->encoder->Uninitialize();
        WelsDestroySVCEncoder(impl_->encoder);
    }
}

bool CpuH264Encoder::encode(const Image& i420, uint64_t timestampUs, bool forceKeyFrame,
                            std::vector<CpuEncodedFrame>& out) {
    if (i420.width != impl_->width || i420.height != impl_->height) return false;
    if (forceKeyFrame) impl_->encoder->ForceIntraFrame(true);
    SSourcePicture pic{};
    pic.iPicWidth = i420.width;
    pic.iPicHeight = i420.height;
    pic.iColorFormat = videoFormatI420;
    for (int i = 0; i < 3; ++i) {
        pic.iStride[i] = i420.stride[i];
        pic.pData[i] = const_cast<uint8_t*>(i420.plane[i].data());
    }
    pic.uiTimeStamp = static_cast<long long>(timestampUs / 1000);
    SFrameBSInfo info{};
    if (impl_->encoder->EncodeFrame(&pic, &info) != cmResultSuccess) return false;
    if (info.eFrameType == videoFrameTypeSkip || info.eFrameType == videoFrameTypeInvalid) return true;
    CpuEncodedFrame frame;
    frame.keyFrame = info.eFrameType == videoFrameTypeIDR || info.eFrameType == videoFrameTypeI;
    frame.timestampUs = timestampUs;
    for (int layer = 0; layer < info.iLayerNum; ++layer) {
        const SLayerBSInfo& l = info.sLayerInfo[layer];
        size_t bytes = 0;
        for (int n = 0; n < l.iNalCount; ++n) bytes += static_cast<size_t>(l.pNalLengthInByte[n]);
        frame.data.insert(frame.data.end(), l.pBsBuf, l.pBsBuf + bytes);
    }
    if (!frame.data.empty()) out.push_back(std::move(frame));
    return true;
}

void CpuH264Encoder::setBitrate(int bitsPerSecond) {
    SBitrateInfo b{};
    b.iLayer = SPATIAL_LAYER_ALL;
    b.iBitrate = bitsPerSecond;
    impl_->encoder->SetOption(ENCODER_OPTION_BITRATE, &b);
    SBitrateInfo m{};
    m.iLayer = SPATIAL_LAYER_ALL;
    m.iBitrate = bitsPerSecond * 3 / 2;
    impl_->encoder->SetOption(ENCODER_OPTION_MAX_BITRATE, &m);
}

struct CpuH264Decoder::Impl {
    ISVCDecoder* decoder = nullptr;
};

std::unique_ptr<CpuH264Decoder> CpuH264Decoder::create() {
    ISVCDecoder* dec = nullptr;
    if (WelsCreateDecoder(&dec) != 0 || !dec) return nullptr;
    SDecodingParam param{};
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    param.eEcActiveIdc = ERROR_CON_DISABLE;  // a damaged picture is not shown: a key frame is asked for
    if (dec->Initialize(&param) != 0) {
        WelsDestroyDecoder(dec);
        return nullptr;
    }
    int quiet = WELS_LOG_QUIET;
    dec->SetOption(DECODER_OPTION_TRACE_LEVEL, &quiet);
    std::unique_ptr<CpuH264Decoder> out(new CpuH264Decoder());
    out->impl_ = std::make_unique<Impl>();
    out->impl_->decoder = dec;
    return out;
}

CpuH264Decoder::~CpuH264Decoder() {
    if (impl_ && impl_->decoder) {
        impl_->decoder->Uninitialize();
        WelsDestroyDecoder(impl_->decoder);
    }
}

bool CpuH264Decoder::decode(const uint8_t* data, size_t size, Image& out, bool& failed, bool picture, double* colourMs) {
    failed = false;
    uint8_t* planes[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info{};
    const DECODING_STATE state = impl_->decoder->DecodeFrameNoDelay(data, static_cast<int>(size), planes, &info);
    if (state != dsErrorFree && !(state & dsFramePending)) {
        // dsNoParamSets and the like: the stream does not make sense yet, or was damaged
        failed = true;
    }
    if (info.iBufferStatus != 1 || !planes[0]) return false;
    const SSysMEMBuffer& m = info.UsrData.sSystemBuffer;
    if (m.iWidth <= 0 || m.iHeight <= 0 || m.iWidth > 16384 || m.iHeight > 16384) {
        failed = true;
        return false;
    }
    if (!picture) return true;
    const uint64_t before = steadyUs();
    if (out.width != m.iWidth || out.height != m.iHeight || out.plane[0].empty()) out = makeBgra(m.iWidth, m.iHeight);
    i420ToBgra(planes[0], m.iStride[0], planes[1], planes[2], m.iStride[1], m.iWidth, m.iHeight, out.plane[0].data(),
               out.stride[0]);
    if (colourMs) *colourMs = (steadyUs() - before) / 1000.0;
    return true;
}

}  // namespace fd::video
