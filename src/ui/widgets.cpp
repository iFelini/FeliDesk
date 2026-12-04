#include "ui/widgets.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

#include "core/util.h"
#include "ui/remote_policy.h"
#include "ui/uiclipboard.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

namespace {

#ifndef _WIN32
// the clipboard of the interface on Linux: kept by the application (ui/app_linux.cpp)
std::wstring clipboardText(HWND) { return uiClipboardText(); }
void setClipboardText(HWND, std::wstring_view text) { uiSetClipboardText(text); }
#else
std::wstring clipboardText(HWND window) {
    std::wstring out;
    if (!OpenClipboard(window)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto p = static_cast<const wchar_t*>(GlobalLock(h))) {
            out.assign(p, wcsnlen(p, GlobalSize(h) / sizeof(wchar_t)));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

void setClipboardText(HWND window, std::wstring_view text) {
    if (!OpenClipboard(window)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (auto p = static_cast<wchar_t*>(GlobalLock(h))) {
            memcpy(p, text.data(), text.size() * sizeof(wchar_t));
            p[text.size()] = 0;
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        }
    }
    CloseClipboard();
}
#endif

bool lowSurrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }
size_t previous(const std::wstring& s, size_t i) {
    if (i == 0) return 0;
    --i;
    if (i > 0 && lowSurrogate(s[i])) --i;
    return i;
}
size_t next(const std::wstring& s, size_t i) {
    if (i >= s.size()) return s.size();
    ++i;
    if (i < s.size() && lowSurrogate(s[i])) ++i;
    return i;
}

}  // namespace

void Ui::beginFrame() {
    order_.clear();
    interactive_.clear();
    clips_.clear();
    scrollStack_.clear();
    tipText_.clear();
    havePopup_ = inPopup_ = modal_ = false;
    textFocus_ = false;
    animating_ = false;
    cursor_ = LoadCursorW(nullptr, IDC_ARROW);
    if (in.pressed) keyboardNav_ = false;
}

void Ui::endFrame() {
    // Tab moves the keyboard focus through the widgets in drawing order.
    for (const KeyEvent& k : in.keys) {
        if (k.vk != VK_TAB || order_.empty()) continue;
        auto it = std::find(order_.begin(), order_.end(), focus_);
        const ptrdiff_t n = static_cast<ptrdiff_t>(order_.size());
        ptrdiff_t i = it == order_.end() ? (k.shift ? n - 1 : 0) : (it - order_.begin() + (k.shift ? -1 : 1) + n) % n;
        focus_ = order_[i];
        keyboardNav_ = true;
        if (auto e = edits_.find(focus_); e != edits_.end()) {
            e->second.anchor = 0;
            e->second.caret = SIZE_MAX;
        }
        InvalidateRect(window, nullptr, FALSE);
    }
    if (in.released) active_.clear();
    // apply the pointer shape only while the mouse really is over this window
    if (in.x > -9999) SetCursor(cursor_);
    if (steadyMs() < refusedUntil_) {
        const std::wstring text = tr(L"Riservato a chi è davanti a questo computer",
                                     L"Only the person at this computer can do that");
        const float w = std::min(c.width() - 24, c.textWidth(text, 13, Weight::Medium) + 40);
        const Rect r{(c.width() - w) / 2, c.height() - 54, w, 40};
        c.fill(r, Color(kWhite, 0.96f), 20);
        c.text(text, r.inset(12, 0), {13, Weight::Medium, Color(kInk), Align::Center});
        animating_ = true;
    }
    if (!tipText_.empty()) {
        const float w = c.textWidth(tipText_, 12.5f) + 22;
        Rect tip{tipAnchor_.cx() - w / 2, tipAnchor_.bottom() + 8, w, 28};
        if (tip.bottom() > c.height() - 4) tip.y = tipAnchor_.y - 36;
        tip.x = std::clamp(tip.x, 6.0f, std::max(6.0f, c.width() - w - 6));
        c.fill(tip, Color(kWhite, 0.96f), 14);
        c.text(tipText_, tip, {12.5f, Weight::Medium, Color(kInk), Align::Center});
    }
}

bool Ui::hovered(const Rect& r) const {
    if (!r.contains(in.x, in.y)) return false;
    for (const Rect& clip : clips_)
        if (!clip.contains(in.x, in.y)) return false;
    if (havePopup_ && !inPopup_ && popup_.contains(in.x, in.y)) return false;
    return true;
}

bool Ui::isInteractive(float x, float y) const {
    return std::any_of(interactive_.begin(), interactive_.end(), [&](const Rect& r) { return r.contains(x, y); });
}

void Ui::refuse() {
    refusedUntil_ = steadyMs() + 2600;
    InvalidateRect(window, nullptr, FALSE);
}

bool Ui::focusable(const std::string& id, const Rect&) {
    if (modal_ && !inPopup_) return false;
    order_.push_back(id);
    return focus_ == id;
}

void Ui::focusRing(const Rect& r, float radius) {
    if (keyboardNav_) c.stroke(r.inset(-3), Color(kBlue), radius + 3, 2);
}

bool Ui::clicked(const std::string& id, const Rect& r, bool enabled) {
    interactive_.push_back(r);
    if (!enabled) return false;
    const bool focused = focusable(id, r);
    const bool hover = hovered(r);
    if (hover) cursor_ = LoadCursorW(nullptr, IDC_HAND);
    if (hover && in.pressed) active_ = id;
    bool result = hover && in.released && active_ == id;
    if (focused && keyboardNav_)
        for (const KeyEvent& k : in.keys)
            if (k.vk == VK_RETURN || k.vk == VK_SPACE) result = true;
    if (result && in.remote && !remoteMayUse(id)) {
        refuse();
        return false;
    }
    return result;
}

float Ui::buttonWidth(std::wstring_view label, bool icon, float height) {
    return c.textWidth(label, height >= 44 ? 15.0f : 13.5f, Weight::Medium) + height + (icon ? 24 : 0);
}

bool Ui::button(const std::string& id, const Rect& r, std::wstring_view label, ButtonKind kind, const char* iconPath,
                bool enabled) {
    const bool result = clicked(id, r, enabled);
    const bool hover = enabled && hovered(r);
    const bool held = hover && in.down && active_ == id;
    const float radius = r.h / 2;
    Color text = kText;
    if (!enabled) c.pushOpacity(0.42f);
    switch (kind) {
        case ButtonKind::Primary:
            c.fill(r, Color(held ? kBlueDeep : kBlue), radius);
            if (hover) c.stripes(r, radius, Color(kWhite, 0.10f));
            break;
        case ButtonKind::Light:
            c.fill(r, Color(kWhite, held ? 0.80f : hover ? 1.0f : 0.92f), radius);
            text = Color(kInk);
            break;
        case ButtonKind::Ghost:
            if (hover) c.fill(r, kChip, radius);
            c.stroke(r, kLineStrong, radius);
            break;
        case ButtonKind::Subtle:
            c.fill(r, hover ? kChipHover : kChip, radius);
            break;
        case ButtonKind::Danger:
            c.fill(r, Color(kDanger, held ? 0.8f : hover ? 1.0f : 0.9f), radius);
            break;
    }
    const float size = r.h >= 44 ? 15.0f : 13.5f;
    const float tw = c.textWidth(label, size, Weight::Medium);
    const float iw = iconPath ? 18.0f : 0, gap = iconPath && !label.empty() ? 8.0f : 0;
    float x = r.cx() - std::min(tw + iw + gap, r.w - 16) / 2;
    if (iconPath) {
        c.path(iconPath, {x, r.cy() - 9, 18, 18}, text, 1.6f);
        x += iw + gap;
    }
    c.text(label, {x, r.y, std::max(0.0f, r.right() - 8 - x), r.h}, {size, Weight::Medium, text});
    if (!enabled) c.popOpacity();
    if (focus_ == id) focusRing(r, radius);
    return result;
}

bool Ui::iconButton(const std::string& id, const Rect& r, const char* iconPath, std::wstring_view tip, ButtonKind kind,
                    bool enabled, int badge) {
    const bool result = clicked(id, r, enabled);
    const bool hover = hovered(r);
    const bool lit = enabled && hover;
    const float radius = std::min(r.w, r.h) / 2;
    Color fg = kText;
    if (!enabled) c.pushOpacity(0.35f);
    switch (kind) {
        case ButtonKind::Primary: c.fill(r, Color(lit ? kBlueDeep : kBlue), radius); break;
        case ButtonKind::Light:
            c.fill(r, Color(kWhite, lit ? 1.0f : 0.92f), radius);
            fg = Color(kInk);
            break;
        case ButtonKind::Danger: c.fill(r, Color(kDanger, lit ? 1.0f : 0.9f), radius); break;
        case ButtonKind::Subtle: c.fill(r, lit ? kChipHover : kChip, radius); break;
        case ButtonKind::Ghost:
            if (lit) c.fill(r, kChipHover, radius);
            c.stroke(r, kLine, radius);
            break;
    }
    const float s = std::min(18.0f, r.w * 0.52f);
    c.path(iconPath, {r.cx() - s / 2, r.cy() - s / 2, s, s}, fg, 1.5f);
    if (!enabled) c.popOpacity();
    if (badge > 0) {
        const Rect b{r.right() - 13, r.y - 3, 17, 17};
        c.fill(b, Color(kDanger), 9);
        c.text(badge > 9 ? L"9+" : std::to_wstring(badge), b, {10.5f, Weight::SemiBold, kText, Align::Center});
    }
    if (hover && !tip.empty()) tooltip(r, tip);
    if (focus_ == id) focusRing(r, radius);
    return result;
}

bool Ui::toggle(const std::string& id, float right, float cy, bool value, bool enabled) {
    const Rect r{right - 46, cy - 13, 46, 26};
    const bool result = clicked(id, r, enabled);
    if (!enabled) c.pushOpacity(0.4f);
    c.fill(r, value ? Color(kBlue) : Color(kWhite, hovered(r) ? 0.18f : 0.12f), 13);
    c.circle(value ? r.right() - 13 : r.x + 13, cy, 9, Color(kWhite, value ? 1.0f : 0.75f));
    if (!enabled) c.popOpacity();
    if (focus_ == id) focusRing(r, 13);
    return result;
}

bool Ui::toggleRow(const std::string& id, Rect& area, std::wstring_view title, std::wstring_view detail, bool value,
                   bool enabled) {
    const float textWidth = area.w - 66;
    const float detailHeight = detail.empty() ? 0 : c.textHeight(detail, textWidth, 12.5f);
    const float height = std::max(46.0f, 24 + detailHeight + (detail.empty() ? 0 : 12));
    const Rect row = area.takeTop(height, 4);
    if (detail.empty()) {
        c.text(title, {row.x, row.y, textWidth, row.h}, {14.5f, Weight::Regular, enabled ? kText : kTextDim});
    } else {
        c.text(title, {row.x, row.y + 4, textWidth, 22}, {14.5f, Weight::Regular, enabled ? kText : kTextDim});
        c.text(detail, {row.x, row.y + 27, textWidth, detailHeight + 2},
               {12.5f, Weight::Light, kTextDim, Align::Start, Align::Start, true});
    }
    return toggle(id, row.right(), row.cy(), value, enabled);
}

bool Ui::checkbox(const std::string& id, const Rect& r, std::wstring_view label, bool value) {
    const bool result = clicked(id, r);
    const Rect box{r.x, r.cy() - 10, 20, 20};
    if (value) {
        c.fill(box, Color(kBlue), 6);
        c.path(icon::kCheck, box.inset(3), kText, 2);
    } else {
        c.fill(box, hovered(r) ? kChipHover : kChip, 6);
        c.stroke(box, kLineStrong, 6);
    }
    c.text(label, {r.x + 30, r.y, r.w - 30, r.h}, {13.5f, Weight::Regular, kTextSoft, Align::Start, Align::Center, true});
    if (focus_ == id) focusRing(box, 6);
    return result;
}

int Ui::segmented(const std::string& id, const Rect& r, const std::vector<std::wstring>& labels, int current,
                  bool enabled) {
    if (labels.empty()) return current;
    if (!enabled) c.pushOpacity(0.4f);
    c.fill(r, Color(kBlack, 0.22f), r.h / 2);
    c.stroke(r, kLine, r.h / 2);
    // widths follow the label lengths so long translations still fit
    std::vector<float> widths;
    float total = 0;
    for (const auto& l : labels) {
        widths.push_back(c.textWidth(l, 13, Weight::Medium) + 28);
        total += widths.back();
    }
    const float k = (r.w - 6) / total;
    float x = r.x + 3;
    int result = current;
    for (size_t i = 0; i < labels.size(); ++i) {
        const Rect item{x, r.y + 3, widths[i] * k, r.h - 6};
        x += item.w;
        const std::string itemId = id + "#" + std::to_string(i);
        if (clicked(itemId, item, enabled)) result = static_cast<int>(i);
        const bool selected = static_cast<int>(i) == current;
        if (selected)
            c.fill(item, Color(kWhite, 0.94f), item.h / 2);
        else if (enabled && hovered(item))
            c.fill(item, kChip, item.h / 2);
        c.text(labels[i], item.inset(4, 0), {13, Weight::Medium, selected ? Color(kInk) : kTextSoft, Align::Center});
        if (focus_ == itemId) focusRing(item, item.h / 2);
    }
    if (!enabled) c.popOpacity();
    return result;
}

void Ui::edit(Edit& e, std::wstring& value, const TextOptions& o) {
    e.caret = std::min(e.caret, value.size());
    e.anchor = std::min(e.anchor, value.size());
    auto selection = [&] { return std::pair{std::min(e.caret, e.anchor), std::max(e.caret, e.anchor)}; };
    auto erase = [&] {
        auto [a, b] = selection();
        value.erase(a, b - a);
        e.caret = e.anchor = a;
    };
    auto insert = [&](std::wstring text) {
        std::wstring filtered;
        for (wchar_t ch : text) {
            if (ch < 32 || ch == 127) continue;
            if (o.digitsOnly && !(ch >= L'0' && ch <= L'9') && ch != L' ') continue;
            filtered += o.uppercase ? static_cast<wchar_t>(std::towupper(ch)) : ch;
        }
        if (filtered.empty()) return;
        erase();
        if (value.size() + filtered.size() > o.maxLength)
            filtered.resize(o.maxLength > value.size() ? o.maxLength - value.size() : 0);
        value.insert(e.caret, filtered);
        e.caret += filtered.size();
        e.anchor = e.caret;
    };
    for (const KeyEvent& k : in.keys) {
        auto [a, b] = selection();
        auto move = [&](size_t to) {
            e.caret = to;
            if (!k.shift) e.anchor = to;
        };
        if (k.ctrl && k.vk == 'A') {
            e.anchor = 0;
            e.caret = value.size();
        } else if (k.ctrl && (k.vk == 'C' || k.vk == 'X')) {
            if (!o.password && a != b) {
                setClipboardText(window, std::wstring_view(value).substr(a, b - a));
                if (k.vk == 'X') erase();
            }
        } else if (k.ctrl && k.vk == 'V') {
            std::wstring text = clipboardText(window);
            if (auto nl = text.find_first_of(L"\r\n"); nl != std::wstring::npos) text.resize(nl);
            insert(text);
        } else if (k.vk == VK_LEFT) {
            move(a != b && !k.shift ? a : previous(value, e.caret));
        } else if (k.vk == VK_RIGHT) {
            move(a != b && !k.shift ? b : next(value, e.caret));
        } else if (k.vk == VK_HOME) {
            move(0);
        } else if (k.vk == VK_END) {
            move(value.size());
        } else if (k.vk == VK_BACK) {
            if (a == b) e.anchor = previous(value, e.caret);
            erase();
        } else if (k.vk == VK_DELETE) {
            if (a == b) e.anchor = next(value, e.caret);
            erase();
        }
    }
    // keep surrogate pairs together when characters arrive one unit at a time
    if (!in.chars.empty()) insert(in.chars);
}

bool Ui::textInput(const std::string& id, const Rect& r, std::wstring& value, const TextOptions& o) {
    interactive_.push_back(r);
    Edit& e = edits_[id];
    const bool hover = hovered(r);
    if (hover) cursor_ = LoadCursorW(nullptr, IDC_IBEAM);
    focusable(id, r);
    const Rect inner = r.inset(r.h >= 44 ? 20.0f : 14.0f, 0);
    auto display = [&] { return o.password ? std::wstring(value.size(), L'•') : value; };
    if (in.pressed) {
        if (hover) {
            focus_ = id;
            e.caret = e.anchor = c.indexAt(display(), in.x - inner.x + e.scroll, o.size, o.weight);
            active_ = id;
        } else if (focus_ == id) {
            focus_.clear();
        }
    } else if (in.down && active_ == id) {
        e.caret = c.indexAt(display(), in.x - inner.x + e.scroll, o.size, o.weight);
    }
    if (hover && in.doubleClick) {
        e.anchor = 0;
        e.caret = value.size();
    }
    const bool focused = focus_ == id;
    bool enter = false;
    if (focused) {
        textFocus_ = true;
        const bool locked = in.remote && !remoteMayUse(id);
        if (locked && (!in.chars.empty() || !in.keys.empty())) refuse();
        if (!locked) edit(e, value, o);
        for (const KeyEvent& k : in.keys) {
            if (k.vk == VK_RETURN && !locked) enter = true;
            if (k.vk == VK_ESCAPE) focus_.clear();
        }
    }
    e.caret = std::min(e.caret, value.size());
    e.anchor = std::min(e.anchor, value.size());

    c.fill(r, Color(kBlack, focused ? 0.34f : 0.24f), r.h / 2);
    c.stroke(r, focused ? Color(kBlue) : hover ? kLineStrong : kLine, r.h / 2, focused ? 1.5f : 1.0f);
    const std::wstring shown = display();
    c.pushClip(inner);
    if (shown.empty()) {
        e.scroll = 0;
        c.text(o.placeholder, inner, {std::min(o.size, 15.0f), Weight::Light, kTextDim});
    } else {
        const float caret = c.caretX(shown, e.caret, o.size, o.weight);
        if (caret - e.scroll > inner.w - 2) e.scroll = caret - inner.w + 2;
        if (caret - e.scroll < 0) e.scroll = caret;
        if (!focused) e.scroll = 0;
        if (focused && e.caret != e.anchor) {
            const float a = c.caretX(shown, std::min(e.caret, e.anchor), o.size, o.weight);
            const float b = c.caretX(shown, std::max(e.caret, e.anchor), o.size, o.weight);
            c.fill({inner.x + a - e.scroll, r.cy() - o.size * 0.75f, b - a, o.size * 1.5f}, Color(kBlue, 0.45f), 3);
        }
        c.text(shown, {inner.x - e.scroll, inner.y, 100000, inner.h}, {o.size, o.weight, kText});
    }
    if (focused) {
        const float x = inner.x + (shown.empty() ? 0 : c.caretX(shown, e.caret, o.size, o.weight) - e.scroll);
        c.fill({std::min(x, inner.right() - 1.5f), r.cy() - o.size * 0.7f, 1.5f, o.size * 1.4f}, Color(kBlue));
    }
    c.popClip();
    return enter;
}

bool Ui::slider(const std::string& id, const Rect& r, float& value, bool enabled) {
    interactive_.push_back(r);
    const bool focused = enabled && focusable(id, r);
    const bool hover = enabled && hovered(r);
    if (hover) cursor_ = LoadCursorW(nullptr, IDC_HAND);
    if (hover && in.pressed) active_ = focus_ = id;
    const bool held = enabled && active_ == id && (in.down || in.released);
    const Rect track{r.x + 8, r.cy() - 2.5f, std::max(1.0f, r.w - 16), 5};
    float wanted = value;
    if (held) wanted = std::clamp((in.x - track.x) / track.w, 0.0f, 1.0f);
    if (focused)
        for (const KeyEvent& k : in.keys) {
            if (k.vk == VK_LEFT || k.vk == VK_DOWN) wanted = std::max(0.0f, wanted - 0.05f);
            if (k.vk == VK_RIGHT || k.vk == VK_UP) wanted = std::min(1.0f, wanted + 0.05f);
            if (k.vk == VK_HOME) wanted = 0.0f;
            if (k.vk == VK_END) wanted = 1.0f;
        }
    wanted = std::round(wanted * 100) / 100;
    bool changed = std::abs(wanted - value) > 0.001f;
    if (changed && in.remote && !remoteMayUse(id)) {
        refuse();
        changed = false;
    }
    if (changed) value = wanted;
    if (!enabled) c.pushOpacity(0.42f);
    c.fill(track, kChipHover, 2.5f);
    if (value > 0) c.fill({track.x, track.y, track.w * value, track.h}, Color(kBlue), 2.5f);
    const float knob = track.x + track.w * value;
    c.circle(knob, track.cy(), held || hover ? 8.0f : 7.0f, Color(kWhite));
    if (focused && keyboardNav_) c.ring(knob, track.cy(), 11, Color(kBlue), 2);
    if (!enabled) c.popOpacity();
    return changed;
}

void Ui::tooltip(const Rect& r, std::wstring_view text) {
    tipText_ = text;
    tipAnchor_ = r;
}

void Ui::card(const Rect& r, float radius) {
    c.fill(r, kCard, radius);
    c.stroke(r, kLine, radius);
}

float Ui::beginScroll(const std::string& id, const Rect& viewport) {
    float& offset = scrolls_[id];
    const float content = contentHeights_[id];
    if (hovered(viewport) && in.wheel != 0) offset -= in.wheel * 60;
    offset = std::clamp(offset, 0.0f, std::max(0.0f, content - viewport.h));
    c.pushClip(viewport);
    clips_.push_back(viewport);
    scrollStack_.push_back({id, viewport});
    return offset;
}

void Ui::endScroll(float contentHeight) {
    if (scrollStack_.empty()) return;
    auto [id, view] = scrollStack_.back();
    scrollStack_.pop_back();
    c.popClip();
    clips_.pop_back();
    if (std::abs(contentHeights_[id] - contentHeight) > 0.5f) InvalidateRect(window, nullptr, FALSE);
    contentHeights_[id] = contentHeight;
    if (contentHeight > view.h + 0.5f) {
        const float thumb = std::max(32.0f, view.h * view.h / contentHeight);
        const float y = view.y + (view.h - thumb) * (scrolls_[id] / (contentHeight - view.h));
        c.fill({view.right() - 4, std::clamp(y, view.y, view.bottom() - thumb), 3.5f, thumb}, Color(kWhite, 0.2f), 2);
    }
}

}  // namespace fd::ui
