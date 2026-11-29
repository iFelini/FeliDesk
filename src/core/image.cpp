#include "core/image.h"

#include <objbase.h>
#include <wincodec.h>

namespace fd {
namespace {

ComPtr<IWICImagingFactory> factory() {
    ComPtr<IWICImagingFactory> f;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    return f;
}

}  // namespace

Bytes encodePng(const Bitmap& image) {
    auto f = factory();
    if (!f || image.width <= 0 || image.height <= 0 ||
        image.bgra.size() < static_cast<size_t>(image.width) * image.height * 4)
        return {};
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(image.width, image.height)))
        return {};
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA) return {};
    if (FAILED(frame->WritePixels(image.height, image.width * 4, static_cast<UINT>(image.bgra.size()),
                                  const_cast<BYTE*>(image.bgra.data()))) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return {};
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return {};
    Bytes out(static_cast<size_t>(stat.cbSize.QuadPart));
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG read = 0;
    if (FAILED(stream->Read(out.data(), static_cast<ULONG>(out.size()), &read)) || read != out.size()) return {};
    return out;
}

std::optional<Bitmap> decodePng(const Bytes& data) {
    auto f = factory();
    if (!f || data.empty()) return std::nullopt;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(f->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data.data()), static_cast<DWORD>(data.size()))) ||
        FAILED(f->CreateDecoder(GUID_ContainerFormatPng, nullptr, &decoder)) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)))
        return std::nullopt;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (!w || !h || static_cast<uint64_t>(w) * h > 64'000'000ull) return std::nullopt;
    if (FAILED(f->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom)))
        return std::nullopt;
    Bitmap b;
    b.width = static_cast<int>(w);
    b.height = static_cast<int>(h);
    b.bgra.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(b.bgra.size()), b.bgra.data())))
        return std::nullopt;
    return b;
}

bool savePng(const Bitmap& image, const fs::path& file) {
    Bytes png = encodePng(image);
    return !png.empty() && writeFileAtomic(file, png.data(), png.size());
}

}  // namespace fd
