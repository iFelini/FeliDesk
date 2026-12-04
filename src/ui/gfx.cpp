#include "ui/gfx.h"
#include "ui/icons.h"

#include <d2d1_3helper.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/log.h"
#include "files/share.h"
#include "ui/backdrop.h"

namespace fd::ui {

GfxCore& GfxCore::get() {
    static GfxCore core;
    return core;
}

GfxCore::GfxCore() {
    D2D1_FACTORY_OPTIONS options{};
    checkHr(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory3), &options,
                              reinterpret_cast<void**>(factory_.GetAddressOf())),
            "Direct2D");
    checkHr(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5),
                                reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
            "DirectWrite");
    recreateDevice();
    loadFonts();
}

void GfxCore::recreateDevice() {
    d2dDevice_.Reset();
    device_ = video::createDevice();
    ComPtr<IDXGIDevice> dxgi;
    checkHr(device_.device.As(&dxgi), "DXGI device");
    checkHr(factory_->CreateDevice(dxgi.Get(), &d2dDevice_), "Direct2D device");
    ++generation_;
}

// The bundled Outfit fonts are read straight from the executable's resources.
void GfxCore::loadFonts() {
    ComPtr<IDWriteFontSetBuilder1> builder;
    if (FAILED(dwrite_->CreateInMemoryFontFileLoader(&loader_)) ||
        FAILED(dwrite_->RegisterFontFileLoader(loader_.Get())))
        return;
    {
        ComPtr<IDWriteFontSetBuilder> base;
        if (FAILED(dwrite_->CreateFontSetBuilder(&base)) || FAILED(base.As(&builder))) return;
    }
    int added = 0;
    for (int id = 201; id <= 204; ++id) {
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        if (!res) continue;
        HGLOBAL data = LoadResource(nullptr, res);
        ComPtr<IDWriteFontFile> file;
        if (data && SUCCEEDED(loader_->CreateInMemoryFontFileReference(dwrite_.Get(), LockResource(data),
                                                                       SizeofResource(nullptr, res), nullptr, &file)) &&
            SUCCEEDED(builder->AddFontFile(file.Get())))
            ++added;
    }
    ComPtr<IDWriteFontSet> set;
    if (!added || FAILED(builder->CreateFontSet(&set)) ||
        FAILED(dwrite_->CreateFontCollectionFromFontSet(set.Get(), &fonts_))) {
        FD_WARN("bundled fonts unavailable, using Segoe UI");
        return;
    }
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(fonts_->FindFamilyName(L"Outfit", &index, &exists)) && exists)
        family_ = L"Outfit";
    else
        fonts_.Reset();
}

IDWriteTextFormat* GfxCore::format(float size, Weight weight) {
    auto& f = formats_[{static_cast<int>(size * 4), static_cast<int>(weight)}];
    if (!f) {
        checkHr(dwrite_->CreateTextFormat(family_.c_str(), fonts_.Get(), static_cast<DWRITE_FONT_WEIGHT>(weight),
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"it-it", &f),
                "text format");
    }
    return f.Get();
}

void Canvas::attach(HWND window, bool transparent) {
    window_ = window;
    transparent_ = transparent;
    reset();
}

void Canvas::reset() {
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset();
    back_.Reset();
    solid_.Reset();
    dc_.Reset();
    visual_.Reset();
    compositionTarget_.Reset();
    composition_.Reset();
    swap_.Reset();
    geometries_.clear();
    backdrop_.Reset();
    pictures_.clear();
}

ID3D11Texture2D* Canvas::prepare() {
    GfxCore& core = GfxCore::get();
    if (generation_ != core.generation()) {
        reset();
        generation_ = core.generation();
    }
    RECT rc{};
    GetClientRect(window_, &rc);
    const UINT w = std::max<LONG>(1, rc.right), h = std::max<LONG>(1, rc.bottom);
    if (!dc_) {
        checkHr(core.d2dDevice()->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_), "device context");
        D2D1_STROKE_STYLE_PROPERTIES p = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                     D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        core.d2d()->CreateStrokeStyle(p, nullptr, 0, &round_);
        p.dashStyle = D2D1_DASH_STYLE_CUSTOM;
        p.dashCap = D2D1_CAP_STYLE_FLAT;
        const float dashes[] = {4.0f, 3.0f};
        core.d2d()->CreateStrokeStyle(p, dashes, 2, &dashed_);
    }
    if (swap_ && (w != pixelW_ || h != pixelH_)) {
        dc_->SetTarget(nullptr);
        target_.Reset();
        back_.Reset();
        if (FAILED(swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, swapFlags_))) swap_.Reset();
    }
    if (!swap_) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        checkHr(core.device().device.As(&dxgi), "DXGI device");
        checkHr(dxgi->GetAdapter(&adapter), "adapter");
        checkHr(adapter->GetParent(IID_PPV_ARGS(&factory)), "DXGI factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Scaling = DXGI_SCALING_NONE;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        swapFlags_ = !transparent_ && canPresentAtOnce() ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        desc.Flags = swapFlags_;
        if (transparent_) {
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            checkHr(factory->CreateSwapChainForComposition(core.device().device.Get(), &desc, nullptr, &swap_),
                    "swap chain");
            visual_.Reset();
            compositionTarget_.Reset();
            checkHr(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition_)), "composition");
            checkHr(composition_->CreateTargetForHwnd(window_, TRUE, &compositionTarget_), "composition target");
            checkHr(composition_->CreateVisual(&visual_), "composition visual");
            checkHr(visual_->SetContent(swap_.Get()), "composition content");
            checkHr(compositionTarget_->SetRoot(visual_.Get()), "composition root");
            checkHr(composition_->Commit(), "composition commit");
        } else {
            checkHr(factory->CreateSwapChainForHwnd(core.device().device.Get(), window_, &desc, nullptr, nullptr,
                                                    &swap_),
                    "swap chain");
        }
        factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
    }
    pixelW_ = w;
    pixelH_ = h;
    if (!back_) checkHr(swap_->GetBuffer(0, IID_PPV_ARGS(&back_)), "back buffer");
    return back_.Get();
}

void Canvas::begin() {
    if (!target_) {
        ComPtr<IDXGISurface> surface;
        checkHr(back_.As(&surface), "surface");
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                              transparent_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
            96 * scale_, 96 * scale_);
        checkHr(dc_->CreateBitmapFromDxgiSurface(surface.Get(), props, &target_), "render target");
    }
    dc_->SetTarget(target_.Get());
    dc_->SetDpi(96 * scale_, 96 * scale_);
    dc_->BeginDraw();
    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
}

bool Canvas::canPresentAtOnce() {
    static const bool can = [] {
        ComPtr<IDXGIFactory5> factory;
        BOOL allowed = FALSE;
        return SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
               SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof allowed)) &&
               allowed;
    }();
    return can;
}

bool Canvas::end(bool vsync, bool atOnce) {
    HRESULT hr = dc_->EndDraw();
    dc_->SetTarget(nullptr);
    target_.Reset();
    back_.Reset();
    if (SUCCEEDED(hr)) {
        DXGI_PRESENT_PARAMETERS params{};
        const UINT how = !vsync && atOnce && (swapFlags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        hr = swap_->Present1(vsync ? 1 : 0, how, &params);
    }
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        FD_WARN("graphics device lost: {}", hrText(hr));
        reset();
        return false;
    }
    return true;
}

ID2D1SolidColorBrush* Canvas::brush(const Color& c) {
    if (!solid_) checkHr(dc_->CreateSolidColorBrush(c.d2d(), &solid_), "brush");
    solid_->SetColor(c.d2d());
    return solid_.Get();
}

void Canvas::clear(const Color& color) { dc_->Clear(color.d2d()); }

void Canvas::fill(const Rect& r, const Color& color, float radius) {
    if (r.w <= 0 || r.h <= 0) return;
    radius = std::min({radius, r.w / 2, r.h / 2});
    if (radius > 0)
        dc_->FillRoundedRectangle({r.d2d(), radius, radius}, brush(color));
    else
        dc_->FillRectangle(r.d2d(), brush(color));
}

void Canvas::stroke(const Rect& r, const Color& color, float radius, float width, bool dashed) {
    if (r.w <= 0 || r.h <= 0) return;
    const Rect i = r.inset(width / 2);
    radius = std::max(0.0f, std::min({radius, r.w / 2, r.h / 2}) - width / 2);
    dc_->DrawRoundedRectangle({i.d2d(), radius, radius}, brush(color), width, dashed ? dashed_.Get() : nullptr);
}

void Canvas::circle(float cx, float cy, float radius, const Color& color) {
    dc_->FillEllipse({{cx, cy}, radius, radius}, brush(color));
}

void Canvas::ring(float cx, float cy, float radius, const Color& color, float width) {
    dc_->DrawEllipse({{cx, cy}, radius, radius}, brush(color), width);
}

void Canvas::arc(float cx, float cy, float radius, float startDeg, float sweepDeg, const Color& color, float width) {
    ComPtr<ID2D1PathGeometry> g;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(GfxCore::get().d2d()->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return;
    auto point = [&](float deg) {
        const float a = deg * 3.14159265f / 180;
        return D2D1::Point2F(cx + radius * std::cos(a), cy + radius * std::sin(a));
    };
    sink->BeginFigure(point(startDeg), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc({point(startDeg + sweepDeg), {radius, radius}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                  sweepDeg > 180 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    dc_->DrawGeometry(g.Get(), brush(color), width, round_.Get());
}

void Canvas::line(float x1, float y1, float x2, float y2, const Color& color, float width) {
    dc_->DrawLine({x1, y1}, {x2, y2}, brush(color), width, round_.Get());
}

void Canvas::gradient(const Rect& r, const std::vector<std::pair<float, Color>>& stops, float x1, float y1, float x2,
                      float y2, float radius) {
    std::vector<D2D1_GRADIENT_STOP> s;
    for (const auto& [pos, color] : stops) s.push_back({pos, color.d2d()});
    ComPtr<ID2D1GradientStopCollection> collection;
    ComPtr<ID2D1LinearGradientBrush> b;
    if (FAILED(dc_->CreateGradientStopCollection(s.data(), static_cast<UINT32>(s.size()), &collection)) ||
        FAILED(dc_->CreateLinearGradientBrush({{x1, y1}, {x2, y2}}, collection.Get(), &b)))
        return;
    if (radius > 0)
        dc_->FillRoundedRectangle({r.d2d(), radius, radius}, b.Get());
    else
        dc_->FillRectangle(r.d2d(), b.Get());
}

void Canvas::glow(float cx, float cy, float rx, float ry, const Color& color) {
    const D2D1_GRADIENT_STOP stops[] = {{0, color.d2d()}, {1, color.alpha(0).d2d()}};
    ComPtr<ID2D1GradientStopCollection> collection;
    ComPtr<ID2D1RadialGradientBrush> b;
    if (FAILED(dc_->CreateGradientStopCollection(stops, 2, &collection)) ||
        FAILED(dc_->CreateRadialGradientBrush({{cx, cy}, {0, 0}, rx, ry}, collection.Get(), &b)))
        return;
    dc_->FillEllipse({{cx, cy}, rx, ry}, b.Get());
}

void Canvas::backdrop() {
    if (!backdrop_ || backdropW_ != pixelW_ || backdropH_ != pixelH_) {
        backdrop_.Reset();
        const auto pixels = paintBackdrop(static_cast<int>(pixelW_), static_cast<int>(pixelH_));
        if (pixels.empty() ||
            FAILED(dc_->CreateBitmap(D2D1::SizeU(pixelW_, pixelH_), pixels.data(), pixelW_ * 4,
                                     D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                              D2D1_ALPHA_MODE_IGNORE)),
                                     &backdrop_)))
            return clear(Color(theme::kWarmDeep));
        backdropW_ = pixelW_;
        backdropH_ = pixelH_;
    }
    // one bitmap pixel on one screen pixel, or the grain would be smoothed away
    dc_->DrawBitmap(backdrop_.Get(), D2D1::RectF(0, 0, width(), height()), 1.0f,
                    D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
}

// Decodes with the codecs of Windows, never larger than what a chat bubble needs.
ID2D1Bitmap* Canvas::loadPicture(const std::wstring& file) {
    if (auto it = pictures_.find(file); it != pictures_.end()) return it->second.Get();
    if (pictures_.size() > 48) pictures_.clear();
    auto& slot = pictures_[file];
    if (!files::pictureContent(file)) return nullptr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)))
        return nullptr;
    UINT w = 0, h = 0;
    // absurd dimensions would exhaust memory while decoding
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h || w > 20000 || h > 20000 ||
        static_cast<uint64_t>(w) * h > 80'000'000)
        return nullptr;
    const float k = std::min(1.0f, 640.0f / std::max(w, h));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), std::max(1u, static_cast<UINT>(w * k)),
                                  std::max(1u, static_cast<UINT>(h * k)), WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                     0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    if (FAILED(dc_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &slot))) slot.Reset();
    return slot.Get();
}

bool Canvas::pictureSize(const std::wstring& file, float& width, float& height) {
    ID2D1Bitmap* b = loadPicture(file);
    if (!b) return false;
    const D2D1_SIZE_U s = b->GetPixelSize();
    width = static_cast<float>(s.width);
    height = static_cast<float>(s.height);
    return true;
}

void Canvas::picture(const std::wstring& file, const Rect& r, float radius) {
    ID2D1Bitmap* b = loadPicture(file);
    ComPtr<ID2D1RoundedRectangleGeometry> mask;
    if (!b || FAILED(GfxCore::get().d2d()->CreateRoundedRectangleGeometry({r.d2d(), radius, radius}, &mask))) return;
    dc_->PushLayer(D2D1::LayerParameters1(r.d2d(), mask.Get()), nullptr);
    dc_->DrawBitmap(b, r.d2d(), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    dc_->PopLayer();
}

void Canvas::stripes(const Rect& r, float radius, const Color& color) {
    ComPtr<ID2D1RoundedRectangleGeometry> mask;
    radius = std::min({radius, r.w / 2, r.h / 2});
    if (FAILED(GfxCore::get().d2d()->CreateRoundedRectangleGeometry({r.d2d(), radius, radius}, &mask))) return;
    dc_->PushLayer(D2D1::LayerParameters1(r.d2d(), mask.Get()), nullptr);
    for (float x = r.x - r.h; x < r.right(); x += 8) line(x, r.bottom(), x + r.h, r.y, color, 2.5f);
    dc_->PopLayer();
}

ComPtr<IDWriteTextLayout> Canvas::layout(std::wstring_view s, float w, float h, const TextStyle& style) {
    GfxCore& core = GfxCore::get();
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(core.dwrite()->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()),
                                               core.format(style.size, style.weight), std::max(0.0f, w),
                                               std::max(0.0f, h), &l)))
        return nullptr;
    l->SetWordWrapping(style.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    l->SetTextAlignment(style.align == Align::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                        : style.align == Align::End  ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                     : DWRITE_TEXT_ALIGNMENT_LEADING);
    l->SetParagraphAlignment(style.valign == Align::Center ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
                             : style.valign == Align::End  ? DWRITE_PARAGRAPH_ALIGNMENT_FAR
                                                           : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    // never cut text mid-glyph: show an ellipsis instead
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> ellipsis;
    core.dwrite()->CreateEllipsisTrimmingSign(l.Get(), &ellipsis);
    l->SetTrimming(&trimming, ellipsis.Get());
    if (style.spacing != 0) {
        ComPtr<IDWriteTextLayout1> l1;
        if (SUCCEEDED(l.As(&l1)))
            l1->SetCharacterSpacing(0, style.spacing, 0, {0, static_cast<UINT32>(s.size())});
    }
    return l;
}

void Canvas::text(std::wstring_view s, const Rect& r, const TextStyle& style) {
    if (s.empty() || r.w <= 0 || r.h <= 0) return;
    if (auto l = layout(s, r.w, r.h, style))
        dc_->DrawTextLayout({r.x, r.y}, l.Get(), brush(style.color),
                            D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

float Canvas::textWidth(std::wstring_view s, float size, Weight weight, float spacing) {
    TextStyle style;
    style.size = size;
    style.weight = weight;
    style.spacing = spacing;
    auto l = layout(s, 10000, 100, style);
    DWRITE_TEXT_METRICS m{};
    if (l) l->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

float Canvas::textHeight(std::wstring_view s, float width, float size, Weight weight) {
    TextStyle style;
    style.size = size;
    style.weight = weight;
    style.wrap = true;
    style.valign = Align::Start;
    auto l = layout(s, width, 10000, style);
    DWRITE_TEXT_METRICS m{};
    if (l) l->GetMetrics(&m);
    return std::ceil(m.height);
}

float Canvas::caretX(std::wstring_view s, size_t index, float size, Weight weight) {
    TextStyle style;
    style.size = size;
    style.weight = weight;
    auto l = layout(s, 100000, 100, style);
    if (!l) return 0;
    float x = 0, y = 0;
    DWRITE_HIT_TEST_METRICS m{};
    l->HitTestTextPosition(static_cast<UINT32>(std::min(index, s.size())), FALSE, &x, &y, &m);
    return x;
}

size_t Canvas::indexAt(std::wstring_view s, float x, float size, Weight weight) {
    TextStyle style;
    style.size = size;
    style.weight = weight;
    auto l = layout(s, 100000, 100, style);
    if (!l) return 0;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    l->HitTestPoint(x, 50, &trailing, &inside, &m);
    return std::min<size_t>(s.size(), m.textPosition + (trailing ? m.length : 0));
}

// Parser for the subset of SVG path syntax used by the icons: M L H V C Q A Z.
ID2D1PathGeometry* Canvas::geometry(const char* data) {
    auto& cached = geometries_[data];
    if (cached) return cached.Get();
    ComPtr<ID2D1PathGeometry> g;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(GfxCore::get().d2d()->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return nullptr;
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    const char* p = data;
    char command = 0;
    float x = 0, y = 0, startX = 0, startY = 0;
    bool open = false;
    auto skip = [&] {
        while (*p == ' ' || *p == ',') ++p;
    };
    auto number = [&] {
        skip();
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        p = end;
        return v;
    };
    while (true) {
        skip();
        if (!*p) break;
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) command = *p++;
        const bool rel = command >= 'a';
        const float ox = rel ? x : 0, oy = rel ? y : 0;
        const char c = static_cast<char>(command & ~0x20);
        if (c == 'Z') {
            if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
            x = startX;
            y = startY;
            command = 0;
            continue;
        }
        if (c == 'M') {
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            x = ox + number();
            y = oy + number();
            startX = x;
            startY = y;
            sink->BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED);
            open = true;
            command = rel ? 'l' : 'L';
            continue;
        }
        if (!open) {
            sink->BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED);
            startX = x;
            startY = y;
            open = true;
        }
        if (c == 'L') {
            x = ox + number();
            y = oy + number();
            sink->AddLine({x, y});
        } else if (c == 'H') {
            x = ox + number();
            sink->AddLine({x, y});
        } else if (c == 'V') {
            y = oy + number();
            sink->AddLine({x, y});
        } else if (c == 'C') {
            D2D1_BEZIER_SEGMENT b;
            b.point1.x = ox + number();
            b.point1.y = oy + number();
            b.point2.x = ox + number();
            b.point2.y = oy + number();
            x = ox + number();
            y = oy + number();
            b.point3 = {x, y};
            sink->AddBezier(b);
        } else if (c == 'Q') {
            D2D1_QUADRATIC_BEZIER_SEGMENT q;
            q.point1.x = ox + number();
            q.point1.y = oy + number();
            x = ox + number();
            y = oy + number();
            q.point2 = {x, y};
            sink->AddQuadraticBezier(q);
        } else if (c == 'A') {
            D2D1_ARC_SEGMENT a{};
            a.size.width = number();
            a.size.height = number();
            a.rotationAngle = number();
            a.arcSize = number() != 0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL;
            a.sweepDirection = number() != 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
            x = ox + number();
            y = oy + number();
            a.point = {x, y};
            sink->AddArc(a);
        } else {
            break;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return nullptr;
    cached = g;
    return cached.Get();
}

void Canvas::path(const char* data, const Rect& r, const Color& color, float strokeWidth, bool filled) {
    ID2D1PathGeometry* g = geometry(data);
    if (!g) return;
    const float s = std::min(r.w, r.h) / 24.0f;
    D2D1_MATRIX_3X2_F old;
    dc_->GetTransform(&old);
    dc_->SetTransform(D2D1::Matrix3x2F::Scale(s, s) *
                      D2D1::Matrix3x2F::Translation(r.cx() - 12 * s, r.cy() - 12 * s) * old);
    if (filled)
        dc_->FillGeometry(g, brush(color));
    else
        dc_->DrawGeometry(g, brush(color), strokeWidth / s, round_.Get());
    dc_->SetTransform(old);
}

void Canvas::logo(const Rect& r) {
    const float size = std::min(r.w, r.h);
    ID2D1PathGeometry* head = geometry(icon::kLogo);
    const D2D1_GRADIENT_STOP stops[] = {{0, Color(icon::kLogoFrom).d2d()}, {1, Color(icon::kLogoTo).d2d()}};
    ComPtr<ID2D1GradientStopCollection> collection;
    ComPtr<ID2D1LinearGradientBrush> shade;
    const float* g = icon::kLogoLine;
    if (!head || FAILED(dc_->CreateGradientStopCollection(stops, 2, &collection)) ||
        FAILED(dc_->CreateLinearGradientBrush({{g[0], g[1]}, {g[2], g[3]}}, collection.Get(), &shade)))
        return;
    // the shape is drawn a little fuller when the mark is small
    const float fuller = size <= 30 ? 1.5f : size <= 40 ? 1.25f : 1.0f;
    const float s = size / 24.0f;
    D2D1_MATRIX_3X2_F old;
    dc_->GetTransform(&old);
    dc_->SetTransform(D2D1::Matrix3x2F::Scale(s, s) *
                      D2D1::Matrix3x2F::Translation(r.cx() - 12 * s, r.cy() - 12 * s) * old);
    dc_->FillGeometry(head, shade.Get());
    dc_->DrawGeometry(head, shade.Get(), icon::kLogoOutline * fuller, round_.Get());
    dc_->SetTransform(old);
    path(icon::kLogoEyes, r, Color(icon::kLogoEyeColour), 1, true);
}

void Canvas::bitmap(const uint8_t* bgra, int width, int height, const Rect& r) {
    if (width <= 0 || height <= 0) return;
    std::vector<uint8_t> premultiplied(bgra, bgra + static_cast<size_t>(width) * height * 4);
    for (size_t i = 0; i < premultiplied.size(); i += 4)
        for (int c = 0; c < 3; ++c)
            premultiplied[i + c] = static_cast<uint8_t>(premultiplied[i + c] * premultiplied[i + 3] / 255);
    ComPtr<ID2D1Bitmap> b;
    if (SUCCEEDED(dc_->CreateBitmap(
            D2D1::SizeU(width, height), premultiplied.data(), width * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &b)))
        dc_->DrawBitmap(b.Get(), r.d2d());
}

void Canvas::pushClip(const Rect& r) { dc_->PushAxisAlignedClip(r.d2d(), D2D1_ANTIALIAS_MODE_ALIASED); }
void Canvas::popClip() { dc_->PopAxisAlignedClip(); }

void Canvas::pushOpacity(float opacity) {
    D2D1_LAYER_PARAMETERS1 p = D2D1::LayerParameters1();
    p.opacity = opacity;
    dc_->PushLayer(p, nullptr);
}
void Canvas::popOpacity() { dc_->PopLayer(); }

}  // namespace fd::ui
