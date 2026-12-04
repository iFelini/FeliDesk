// The Linux canvas: the same drawing interface as the Direct2D one (ui/gfx.cpp), with Cairo. A
// frame is drawn into a picture in memory the size of the window and then copied to it.
#include <cairo/cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "files/share.h"
#include "ui/backdrop.h"
#include "ui/gfx.h"
#include "ui/icons.h"
#include "ui/x11_present.h"
#include "video/cpu_image.h"

namespace fd::ui {
namespace {

constexpr double kPi = 3.14159265358979323846;

// The bundled fonts are looked for beside the program, in the installed place, and in the source tree.
std::string findFont(const char* name) {
    std::vector<fs::path> dirs;
    const fs::path exe = exePath().parent_path();
    dirs.push_back(exe / "fonts");
    dirs.push_back(exe.parent_path() / "share" / "felidesk" / "fonts");
    dirs.push_back("/usr/share/felidesk/fonts");
    dirs.push_back("/usr/local/share/felidesk/fonts");
#ifdef FD_SOURCE_FONT_DIR
    dirs.push_back(FD_SOURCE_FONT_DIR);
#endif
    std::error_code ec;
    for (const auto& d : dirs)
        if (fs::exists(d / name, ec)) return (d / name).string();
    return {};
}

struct Fonts {
    FT_Library library = nullptr;
    FT_Face faces[4] = {};
    cairo_font_face_t* cairoFaces[4] = {};
    bool bundled = false;

    Fonts() {
        if (FT_Init_FreeType(&library) != 0) return;
        const char* files[4] = {"Outfit-Light.ttf", "Outfit-Regular.ttf", "Outfit-Medium.ttf", "Outfit-SemiBold.ttf"};
        int loaded = 0;
        for (int i = 0; i < 4; ++i) {
            const std::string path = findFont(files[i]);
            if (!path.empty() && FT_New_Face(library, path.c_str(), 0, &faces[i]) == 0) {
                cairoFaces[i] = cairo_ft_font_face_create_for_ft_face(faces[i], 0);
                ++loaded;
            }
        }
        bundled = loaded == 4;
        if (!bundled) FD_WARN("the bundled fonts were not found: a system font is used");
    }
    // 0 light, 1 regular, 2 medium, 3 semibold
    static int slot(Weight w) {
        switch (w) {
            case Weight::Light: return 0;
            case Weight::Medium: return 2;
            case Weight::SemiBold: return 3;
            default: return 1;
        }
    }
    void apply(cairo_t* cr, float size, Weight w) const {
        if (bundled)
            cairo_set_font_face(cr, cairoFaces[slot(w)]);
        else
            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                                   w == Weight::SemiBold || w == Weight::Medium ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, size);
    }
};

Fonts& fonts() {
    static Fonts f;
    return f;
}

void roundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w / 2, h / 2});
    if (r <= 0) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -kPi / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, kPi / 2);
    cairo_arc(cr, x + r, y + h - r, r, kPi / 2, kPi);
    cairo_arc(cr, x + r, y + r, r, kPi, 3 * kPi / 2);
    cairo_close_path(cr);
}

void setColor(cairo_t* cr, const Color& c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

// One line of laid out text
struct Line {
    std::wstring text;
    float width = 0;
};

}  // namespace

struct Canvas::Impl {
    cairo_surface_t* surface = nullptr;
    cairo_t* cr = nullptr;
    cairo_surface_t* backdrop = nullptr;
    int backdropW = 0, backdropH = 0;
    std::vector<float> opacities;
    struct Picture {
        cairo_surface_t* surface = nullptr;
    };
    std::map<std::wstring, Picture> pictures;
    cairo_t* measure = nullptr;  // for text sizes, without a frame
    cairo_surface_t* measureSurface = nullptr;

    cairo_t* scratch() {
        if (!measure) {
            measureSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
            measure = cairo_create(measureSurface);
        }
        return measure;
    }
    ~Impl() {
        if (cr) cairo_destroy(cr);
        if (surface) cairo_surface_destroy(surface);
        if (backdrop) cairo_surface_destroy(backdrop);
        for (auto& [_, p] : pictures)
            if (p.surface) cairo_surface_destroy(p.surface);
        if (measure) cairo_destroy(measure);
        if (measureSurface) cairo_surface_destroy(measureSurface);
    }
};

Canvas::Canvas() : impl_(new Impl) {}
Canvas::~Canvas() { delete impl_; }

void Canvas::attach(HWND window, bool) {
    window_ = window;
    reset();
}

void Canvas::reset() {
    if (impl_->cr) cairo_destroy(impl_->cr);
    if (impl_->surface) cairo_surface_destroy(impl_->surface);
    impl_->cr = nullptr;
    impl_->surface = nullptr;
    if (impl_->backdrop) cairo_surface_destroy(impl_->backdrop);
    impl_->backdrop = nullptr;
    impl_->backdropW = impl_->backdropH = 0;
}

void Canvas::resize(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (impl_->surface && w == pixelW_ && h == pixelH_) return;
    if (impl_->cr) cairo_destroy(impl_->cr);
    if (impl_->surface) cairo_surface_destroy(impl_->surface);
    impl_->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    impl_->cr = nullptr;
    pixelW_ = w;
    pixelH_ = h;
}

void Canvas::begin() {
    if (!impl_->surface) resize(pixelW_, pixelH_);
    if (impl_->cr) cairo_destroy(impl_->cr);
    impl_->cr = cairo_create(impl_->surface);
    cairo_scale(impl_->cr, scale_, scale_);
    cairo_set_antialias(impl_->cr, CAIRO_ANTIALIAS_GRAY);
    impl_->opacities.clear();
}

bool Canvas::end(bool) {
    if (!impl_->surface || !impl_->cr) return false;
    cairo_destroy(impl_->cr);
    impl_->cr = nullptr;
    cairo_surface_flush(impl_->surface);
    return presentSurface(window_, cairo_image_surface_get_data(impl_->surface), pixelW_, pixelH_,
                          cairo_image_surface_get_stride(impl_->surface));
}

const uint8_t* Canvas::pixels(int& width, int& height, int& stride) const {
    width = pixelW_;
    height = pixelH_;
    stride = impl_->surface ? cairo_image_surface_get_stride(impl_->surface) : 0;
    if (impl_->surface) cairo_surface_flush(impl_->surface);
    return impl_->surface ? cairo_image_surface_get_data(impl_->surface) : nullptr;
}

#define CR impl_->cr

void Canvas::clear(const Color& color) {
    cairo_save(CR);
    cairo_identity_matrix(CR);
    cairo_set_operator(CR, CAIRO_OPERATOR_SOURCE);
    setColor(CR, color);
    cairo_paint(CR);
    cairo_restore(CR);
}

void Canvas::fill(const Rect& r, const Color& color, float radius) {
    if (r.w <= 0 || r.h <= 0) return;
    roundedRect(CR, r.x, r.y, r.w, r.h, radius);
    setColor(CR, color);
    cairo_fill(CR);
}

void Canvas::stroke(const Rect& r, const Color& color, float radius, float width, bool dashed) {
    if (r.w <= 0 || r.h <= 0) return;
    const Rect i = r.inset(width / 2);
    radius = std::max(0.0f, std::min({radius, r.w / 2, r.h / 2}) - width / 2);
    roundedRect(CR, i.x, i.y, i.w, i.h, radius);
    setColor(CR, color);
    cairo_set_line_width(CR, width);
    cairo_set_line_cap(CR, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(CR, CAIRO_LINE_JOIN_ROUND);
    if (dashed) {
        const double d[] = {4.0 * width, 3.0 * width};
        cairo_set_dash(CR, d, 2, 0);
    }
    cairo_stroke(CR);
    cairo_set_dash(CR, nullptr, 0, 0);
}

void Canvas::circle(float cx, float cy, float radius, const Color& color) {
    cairo_new_path(CR);
    cairo_arc(CR, cx, cy, radius, 0, 2 * kPi);
    setColor(CR, color);
    cairo_fill(CR);
}

void Canvas::ring(float cx, float cy, float radius, const Color& color, float width) {
    cairo_new_path(CR);
    cairo_arc(CR, cx, cy, radius, 0, 2 * kPi);
    setColor(CR, color);
    cairo_set_line_width(CR, width);
    cairo_stroke(CR);
}

void Canvas::arc(float cx, float cy, float radius, float startDeg, float sweepDeg, const Color& color, float width) {
    cairo_new_path(CR);
    cairo_arc(CR, cx, cy, radius, startDeg * kPi / 180, (startDeg + sweepDeg) * kPi / 180);
    setColor(CR, color);
    cairo_set_line_width(CR, width);
    cairo_set_line_cap(CR, CAIRO_LINE_CAP_ROUND);
    cairo_stroke(CR);
}

void Canvas::line(float x1, float y1, float x2, float y2, const Color& color, float width) {
    cairo_new_path(CR);
    cairo_move_to(CR, x1, y1);
    cairo_line_to(CR, x2, y2);
    setColor(CR, color);
    cairo_set_line_width(CR, width);
    cairo_set_line_cap(CR, CAIRO_LINE_CAP_ROUND);
    cairo_stroke(CR);
}

void Canvas::gradient(const Rect& r, const std::vector<std::pair<float, Color>>& stops, float x1, float y1, float x2, float y2,
                      float radius) {
    cairo_pattern_t* p = cairo_pattern_create_linear(x1, y1, x2, y2);
    for (const auto& [pos, c] : stops) cairo_pattern_add_color_stop_rgba(p, pos, c.r, c.g, c.b, c.a);
    roundedRect(CR, r.x, r.y, r.w, r.h, radius);
    cairo_set_source(CR, p);
    cairo_fill(CR);
    cairo_pattern_destroy(p);
}

void Canvas::glow(float cx, float cy, float rx, float ry, const Color& color) {
    if (rx <= 0 || ry <= 0) return;
    cairo_save(CR);
    cairo_translate(CR, cx, cy);
    cairo_scale(CR, rx, ry);
    cairo_pattern_t* p = cairo_pattern_create_radial(0, 0, 0, 0, 0, 1);
    cairo_pattern_add_color_stop_rgba(p, 0, color.r, color.g, color.b, color.a);
    cairo_pattern_add_color_stop_rgba(p, 1, color.r, color.g, color.b, 0);
    cairo_set_source(CR, p);
    cairo_arc(CR, 0, 0, 1, 0, 2 * kPi);
    cairo_fill(CR);
    cairo_pattern_destroy(p);
    cairo_restore(CR);
}

void Canvas::stripes(const Rect& r, float radius, const Color& color) {
    cairo_save(CR);
    roundedRect(CR, r.x, r.y, r.w, r.h, std::min({radius, r.w / 2, r.h / 2}));
    cairo_clip(CR);
    for (float x = r.x - r.h; x < r.right(); x += 8) line(x, r.bottom(), x + r.h, r.y, color, 2.5f);
    cairo_restore(CR);
}

void Canvas::backdrop() {
    if (!impl_->backdrop || impl_->backdropW != pixelW_ || impl_->backdropH != pixelH_) {
        if (impl_->backdrop) cairo_surface_destroy(impl_->backdrop);
        impl_->backdrop = nullptr;
        auto pixels = paintBackdrop(pixelW_, pixelH_);
        if (pixels.empty()) return clear(Color(theme::kWarmDeep));
        impl_->backdrop = cairo_image_surface_create(CAIRO_FORMAT_RGB24, pixelW_, pixelH_);
        cairo_surface_flush(impl_->backdrop);
        uint8_t* dst = cairo_image_surface_get_data(impl_->backdrop);
        const int stride = cairo_image_surface_get_stride(impl_->backdrop);
        for (int y = 0; y < pixelH_; ++y) std::memcpy(dst + static_cast<size_t>(y) * stride, pixels.data() + static_cast<size_t>(y) * pixelW_ * 4, static_cast<size_t>(pixelW_) * 4);
        cairo_surface_mark_dirty(impl_->backdrop);
        impl_->backdropW = pixelW_;
        impl_->backdropH = pixelH_;
    }
    // one bitmap pixel on one screen pixel, or the grain would be smoothed away
    cairo_save(CR);
    cairo_identity_matrix(CR);
    cairo_set_source_surface(CR, impl_->backdrop, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(CR), CAIRO_FILTER_NEAREST);
    cairo_set_operator(CR, CAIRO_OPERATOR_SOURCE);
    cairo_paint(CR);
    cairo_restore(CR);
}

bool Canvas::pictureSize(const std::wstring& file, float& width, float& height) {
    auto it = impl_->pictures.find(file);
    if (it == impl_->pictures.end()) {
        if (impl_->pictures.size() > 48) {
            for (auto& [_, p] : impl_->pictures)
                if (p.surface) cairo_surface_destroy(p.surface);
            impl_->pictures.clear();
        }
        Impl::Picture pic;
        // only the formats that Cairo reads itself: PNG
        if (files::pictureContent(file)) {
            cairo_surface_t* s = cairo_image_surface_create_from_png(narrow(file).c_str());
            if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(s) > 0 &&
                cairo_image_surface_get_width(s) < 20000 && cairo_image_surface_get_height(s) < 20000)
                pic.surface = s;
            else
                cairo_surface_destroy(s);
        }
        it = impl_->pictures.emplace(file, pic).first;
    }
    if (!it->second.surface) return false;
    const float w = static_cast<float>(cairo_image_surface_get_width(it->second.surface));
    const float h = static_cast<float>(cairo_image_surface_get_height(it->second.surface));
    const float k = std::min(1.0f, 640.0f / std::max(w, h));
    width = w * k;
    height = h * k;
    return true;
}

void Canvas::picture(const std::wstring& file, const Rect& r, float radius) {
    float w = 0, h = 0;
    if (!pictureSize(file, w, h)) return;
    cairo_surface_t* s = impl_->pictures[file].surface;
    cairo_save(CR);
    roundedRect(CR, r.x, r.y, r.w, r.h, radius);
    cairo_clip(CR);
    cairo_translate(CR, r.x, r.y);
    cairo_scale(CR, r.w / cairo_image_surface_get_width(s), r.h / cairo_image_surface_get_height(s));
    cairo_set_source_surface(CR, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(CR), CAIRO_FILTER_BILINEAR);
    cairo_paint(CR);
    cairo_restore(CR);
}

void Canvas::bitmap(const uint8_t* bgra, int width, int height, const Rect& r) {
    if (width <= 0 || height <= 0 || r.w <= 0 || r.h <= 0) return;
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    uint8_t* dst = cairo_image_surface_get_data(s);
    const int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const uint8_t* p = bgra + (static_cast<size_t>(y) * width + x) * 4;
            uint8_t* q = dst + static_cast<size_t>(y) * stride + x * 4;
            q[0] = static_cast<uint8_t>(p[0] * p[3] / 255);  // premultiplied
            q[1] = static_cast<uint8_t>(p[1] * p[3] / 255);
            q[2] = static_cast<uint8_t>(p[2] * p[3] / 255);
            q[3] = p[3];
        }
    cairo_surface_mark_dirty(s);
    cairo_save(CR);
    cairo_translate(CR, r.x, r.y);
    cairo_scale(CR, r.w / width, r.h / height);
    cairo_set_source_surface(CR, s, 0, 0);
    cairo_paint(CR);
    cairo_restore(CR);
    cairo_surface_destroy(s);
}

void Canvas::frame(const uint8_t* bgra, int width, int height, int stride, const Rect& r) {
    if (width <= 0 || height <= 0 || r.w <= 0 || r.h <= 0) return;
    // The two by two filter of Cairo is quick (its "good" one takes longer than a whole frame lasts) but
    // reads too few pixels below half size: a large reduction is first halved, as often as needed.
    video::Image halved[2];
    int turn = 0;
    while (r.w * scale_ < width * 0.5f && width >= 4 && height >= 4) {
        video::Image& next = halved[turn];
        video::halveBgra(bgra, stride, width, height, next);
        bgra = next.plane[0].data();
        width = next.width;
        height = next.height;
        stride = next.stride[0];
        turn = 1 - turn;
    }
    cairo_surface_t* s = cairo_image_surface_create_for_data(const_cast<uint8_t*>(bgra), CAIRO_FORMAT_RGB24, width, height, stride);
    cairo_save(CR);
    cairo_translate(CR, r.x, r.y);
    cairo_scale(CR, r.w / width, r.h / height);
    cairo_set_source_surface(CR, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(CR), CAIRO_FILTER_BILINEAR);
    cairo_pattern_set_extend(cairo_get_source(CR), CAIRO_EXTEND_PAD);
    cairo_rectangle(CR, 0, 0, width, height);
    cairo_fill(CR);
    cairo_restore(CR);
    cairo_surface_destroy(s);
}

void Canvas::pushClip(const Rect& r) {
    cairo_save(CR);
    cairo_rectangle(CR, r.x, r.y, r.w, r.h);
    cairo_clip(CR);
}
void Canvas::popClip() { cairo_restore(CR); }

void Canvas::pushOpacity(float opacity) {
    impl_->opacities.push_back(opacity);
    cairo_save(CR);
    cairo_push_group(CR);
}
void Canvas::popOpacity() {
    if (impl_->opacities.empty()) return;
    const float o = impl_->opacities.back();
    impl_->opacities.pop_back();
    cairo_pop_group_to_source(CR);
    cairo_paint_with_alpha(CR, o);
    cairo_restore(CR);
}

// ---- text

namespace {

float advance(cairo_t* cr, const std::wstring& s, size_t from, size_t to, float spacing) {
    if (to <= from) return 0;
    const std::string utf8 = narrow(std::wstring_view(s).substr(from, to - from));
    cairo_text_extents_t e;
    cairo_text_extents(cr, utf8.c_str(), &e);
    return static_cast<float>(e.x_advance) + spacing * static_cast<float>(to - from);
}

// The text of `s` cut into lines no wider than `width` (when wrapping), by words.
std::vector<Line> lines(cairo_t* cr, std::wstring_view text, float width, bool wrap, float spacing) {
    std::vector<Line> out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) end = text.size();
        std::wstring paragraph(text.substr(start, end - start));
        if (!paragraph.empty() && paragraph.back() == L'\r') paragraph.pop_back();
        if (!wrap) {
            out.push_back({paragraph, advance(cr, paragraph, 0, paragraph.size(), spacing)});
        } else {
            size_t from = 0;
            while (from < paragraph.size() || out.empty() || from == 0) {
                // the longest run of words that fits
                size_t best = from, probe = from;
                while (probe < paragraph.size()) {
                    size_t next = paragraph.find(L' ', probe + 1);
                    if (next == std::wstring::npos) next = paragraph.size();
                    if (advance(cr, paragraph, from, next, spacing) > width && best > from) break;
                    best = next;
                    probe = next;
                    if (advance(cr, paragraph, from, next, spacing) > width) break;
                }
                if (best == from) best = paragraph.size();
                // a single word wider than the line is cut where it no longer fits
                if (advance(cr, paragraph, from, best, spacing) > width && best - from > 1) {
                    size_t cut = from + 1;
                    while (cut < best && advance(cr, paragraph, from, cut + 1, spacing) <= width) ++cut;
                    best = cut;
                }
                std::wstring piece = paragraph.substr(from, best - from);
                while (!piece.empty() && piece.back() == L' ') piece.pop_back();
                out.push_back({piece, advance(cr, piece, 0, piece.size(), spacing)});
                from = best;
                while (from < paragraph.size() && paragraph[from] == L' ') ++from;
                if (from >= paragraph.size()) break;
            }
        }
        if (end >= text.size()) break;
        start = end + 1;
    }
    if (out.empty()) out.push_back({});
    return out;
}

}  // namespace

void Canvas::text(std::wstring_view s, const Rect& r, const TextStyle& style) {
    if (s.empty() || r.w <= 0 || r.h <= 0) return;
    Fonts& f = fonts();
    cairo_save(CR);
    f.apply(CR, style.size, style.weight);
    cairo_font_extents_t fe;
    cairo_font_extents(CR, &fe);
    const float lineHeight = static_cast<float>(fe.height);
    auto laid = lines(CR, s, r.w, style.wrap, style.spacing);
    const float block = lineHeight * static_cast<float>(laid.size());
    float y = r.y;
    if (style.valign == Align::Center) y = r.y + (r.h - block) / 2;
    else if (style.valign == Align::End) y = r.bottom() - block;
    cairo_rectangle(CR, r.x, r.y, r.w, r.h);
    cairo_clip(CR);
    setColor(CR, style.color);
    for (auto& line : laid) {
        std::wstring shown = line.text;
        float width = line.width;
        if (!style.wrap && width > r.w) {
            // never cut mid-glyph: end with an ellipsis instead
            const float dots = advance(CR, L"…", 0, 1, 0);
            size_t keep = shown.size();
            while (keep > 0 && advance(CR, shown, 0, keep, style.spacing) + dots > r.w) --keep;
            shown = shown.substr(0, keep) + L"…";
            width = advance(CR, shown, 0, shown.size(), style.spacing);
        }
        float x = r.x;
        if (style.align == Align::Center) x = r.x + (r.w - width) / 2;
        else if (style.align == Align::End) x = r.right() - width;
        const float baseline = y + static_cast<float>(fe.ascent);
        if (style.spacing == 0) {
            cairo_move_to(CR, x, baseline);
            cairo_show_text(CR, narrow(shown).c_str());
        } else {
            for (size_t i = 0; i < shown.size(); ++i) {
                const std::string one = narrow(std::wstring_view(shown).substr(i, 1));
                cairo_move_to(CR, x + advance(CR, shown, 0, i, style.spacing), baseline);
                cairo_show_text(CR, one.c_str());
            }
        }
        y += lineHeight;
    }
    cairo_restore(CR);
}

float Canvas::textWidth(std::wstring_view s, float size, Weight weight, float spacing) {
    cairo_t* cr = impl_->scratch();
    fonts().apply(cr, size, weight);
    std::wstring text(s);
    return std::ceil(advance(cr, text, 0, text.size(), spacing));
}

float Canvas::textHeight(std::wstring_view s, float width, float size, Weight weight) {
    cairo_t* cr = impl_->scratch();
    fonts().apply(cr, size, weight);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    return std::ceil(static_cast<float>(fe.height) * static_cast<float>(lines(cr, s, width, true, 0).size()));
}

float Canvas::caretX(std::wstring_view s, size_t index, float size, Weight weight) {
    cairo_t* cr = impl_->scratch();
    fonts().apply(cr, size, weight);
    std::wstring text(s);
    return advance(cr, text, 0, std::min(index, text.size()), 0);
}

size_t Canvas::indexAt(std::wstring_view s, float x, float size, Weight weight) {
    cairo_t* cr = impl_->scratch();
    fonts().apply(cr, size, weight);
    std::wstring text(s);
    float before = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const float after = advance(cr, text, 0, i + 1, 0);
        if (x < (before + after) / 2) return i;
        before = after;
    }
    return text.size();
}

// ---- paths in SVG syntax (M L H V C Q A Z), 24 x 24 grid

namespace {

void svgArc(cairo_t* cr, double x1, double y1, double rx, double ry, double phiDeg, bool large, bool sweep, double x2, double y2) {
    if (rx == 0 || ry == 0) return cairo_line_to(cr, x2, y2);
    rx = std::fabs(rx);
    ry = std::fabs(ry);
    const double phi = phiDeg * kPi / 180, c = std::cos(phi), s = std::sin(phi);
    const double dx = (x1 - x2) / 2, dy = (y1 - y2) / 2;
    const double x1p = c * dx + s * dy, y1p = -s * dx + c * dy;
    const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1) {
        rx *= std::sqrt(lambda);
        ry *= std::sqrt(lambda);
    }
    const double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    const double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    double k = den == 0 ? 0 : std::sqrt(std::max(0.0, num / den));
    if (large == sweep) k = -k;
    const double cxp = k * rx * y1p / ry, cyp = -k * ry * x1p / rx;
    const double cx = c * cxp - s * cyp + (x1 + x2) / 2, cy = s * cxp + c * cyp + (y1 + y2) / 2;
    auto angle = [](double ux, double uy, double vx, double vy) {
        const double a = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
        return a;
    };
    const double t1 = angle(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry);
    double dt = angle((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry);
    if (!sweep && dt > 0) dt -= 2 * kPi;
    if (sweep && dt < 0) dt += 2 * kPi;
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, phi);
    cairo_scale(cr, rx, ry);
    if (sweep)
        cairo_arc(cr, 0, 0, 1, t1, t1 + dt);
    else
        cairo_arc_negative(cr, 0, 0, 1, t1, t1 + dt);
    cairo_restore(cr);
}

// Adds the path to the current one of `cr`; `closed` tells whether the last figure was closed.
void svgPath(cairo_t* cr, const char* data) {
    const char* p = data;
    char command = 0;
    double x = 0, y = 0, startX = 0, startY = 0;
    bool open = false;
    auto skip = [&] {
        while (*p == ' ' || *p == ',') ++p;
    };
    auto number = [&] {
        skip();
        char* end = nullptr;
        const double v = std::strtod(p, &end);
        p = end;
        return v;
    };
    cairo_new_path(cr);
    while (true) {
        skip();
        if (!*p) break;
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) command = *p++;
        const bool rel = command >= 'a';
        const double ox = rel ? x : 0, oy = rel ? y : 0;
        const char c = static_cast<char>(command & ~0x20);
        if (c == 'Z') {
            if (open) cairo_close_path(cr);
            open = false;
            x = startX;
            y = startY;
            command = 0;
            continue;
        }
        if (c == 'M') {
            x = ox + number();
            y = oy + number();
            startX = x;
            startY = y;
            cairo_move_to(cr, x, y);
            open = true;
            command = rel ? 'l' : 'L';
            continue;
        }
        if (!open) {
            cairo_move_to(cr, x, y);
            startX = x;
            startY = y;
            open = true;
        }
        if (c == 'L') {
            x = ox + number();
            y = oy + number();
            cairo_line_to(cr, x, y);
        } else if (c == 'H') {
            x = ox + number();
            cairo_line_to(cr, x, y);
        } else if (c == 'V') {
            y = oy + number();
            cairo_line_to(cr, x, y);
        } else if (c == 'C') {
            const double x1 = ox + number(), y1 = oy + number(), x2 = ox + number(), y2 = oy + number();
            x = ox + number();
            y = oy + number();
            cairo_curve_to(cr, x1, y1, x2, y2, x, y);
        } else if (c == 'Q') {
            const double qx = ox + number(), qy = oy + number();
            const double nx = ox + number(), ny = oy + number();
            cairo_curve_to(cr, x + 2.0 / 3 * (qx - x), y + 2.0 / 3 * (qy - y), nx + 2.0 / 3 * (qx - nx), ny + 2.0 / 3 * (qy - ny), nx, ny);
            x = nx;
            y = ny;
        } else if (c == 'A') {
            const double rx = number(), ry = number(), rot = number();
            const bool large = number() != 0, sweep = number() != 0;
            const double nx = ox + number(), ny = oy + number();
            svgArc(cr, x, y, rx, ry, rot, large, sweep, nx, ny);
            x = nx;
            y = ny;
        } else {
            break;
        }
    }
}

}  // namespace

void Canvas::path(const char* data, const Rect& r, const Color& color, float strokeWidth, bool filled) {
    const float s = std::min(r.w, r.h) / 24.0f;
    cairo_save(CR);
    cairo_translate(CR, r.cx() - 12 * s, r.cy() - 12 * s);
    cairo_scale(CR, s, s);
    svgPath(CR, data);
    setColor(CR, color);
    if (filled) {
        cairo_set_fill_rule(CR, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_fill(CR);
    } else {
        cairo_set_line_width(CR, strokeWidth / s);
        cairo_set_line_cap(CR, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(CR, CAIRO_LINE_JOIN_ROUND);
        cairo_stroke(CR);
    }
    cairo_restore(CR);
}

void Canvas::logo(const Rect& r) {
    const float size = std::min(r.w, r.h);
    const float* g = icon::kLogoLine;
    const float fuller = size <= 30 ? 1.5f : size <= 40 ? 1.25f : 1.0f;
    const float s = size / 24.0f;
    cairo_save(CR);
    cairo_translate(CR, r.cx() - 12 * s, r.cy() - 12 * s);
    cairo_scale(CR, s, s);
    cairo_pattern_t* shade = cairo_pattern_create_linear(g[0], g[1], g[2], g[3]);
    const Color from(icon::kLogoFrom), to(icon::kLogoTo);
    cairo_pattern_add_color_stop_rgba(shade, 0, from.r, from.g, from.b, from.a);
    cairo_pattern_add_color_stop_rgba(shade, 1, to.r, to.g, to.b, to.a);
    svgPath(CR, icon::kLogo);
    cairo_set_source(CR, shade);
    cairo_set_fill_rule(CR, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_fill_preserve(CR);
    cairo_set_line_width(CR, icon::kLogoOutline * fuller);
    cairo_set_line_join(CR, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(CR);
    cairo_pattern_destroy(shade);
    cairo_restore(CR);
    path(icon::kLogoEyes, r, Color(icon::kLogoEyeColour), 1, true);
}

}  // namespace fd::ui
