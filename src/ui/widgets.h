// A small immediate mode widget set drawn with Canvas. Every window rebuilds its content
// each frame; widgets report clicks right where they are declared.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ui/gfx.h"
#include "ui/icons.h"

namespace fd::ui {

struct KeyEvent {
    UINT vk;
    bool shift, ctrl;
};

struct Input {
    float x = -10000, y = -10000;
    bool down = false;
    bool pressed = false;
    bool released = false;
    bool doubleClick = false;
    float wheel = 0;
    std::vector<KeyEvent> keys;
    std::wstring chars;
    // Some of this frame's input came from the remote operator (see remote_policy.h).
    bool remote = false;
    void endFrame() {
        pressed = released = doubleClick = remote = false;
        wheel = 0;
        keys.clear();
        chars.clear();
    }
};

enum class ButtonKind { Primary, Light, Ghost, Subtle, Danger };

struct TextOptions {
    std::wstring placeholder;
    bool password = false;
    bool uppercase = false;
    bool digitsOnly = false;  // digits and spaces
    size_t maxLength = 256;
    float size = 15;
    Weight weight = Weight::Regular;
    float spacing = 0;
};

class Ui {
public:
    explicit Ui(Canvas& canvas) : c(canvas) {}
    Canvas& c;
    Input in;
    HWND window{};

    void beginFrame();
    void endFrame();

    // Mouse hit test honouring clip rectangles and open popups.
    bool hovered(const Rect& r) const;
    bool clicked(const std::string& id, const Rect& r, bool enabled = true);
    bool button(const std::string& id, const Rect& r, std::wstring_view label, ButtonKind kind,
                const char* icon = nullptr, bool enabled = true);
    float buttonWidth(std::wstring_view label, bool icon = false, float height = 40);
    bool iconButton(const std::string& id, const Rect& r, const char* icon, std::wstring_view tip,
                    ButtonKind kind = ButtonKind::Ghost, bool enabled = true, int badge = 0);
    bool toggle(const std::string& id, float right, float cy, bool value, bool enabled = true);
    // A full row with title, optional description and a switch; returns true when flipped.
    bool toggleRow(const std::string& id, Rect& area, std::wstring_view title, std::wstring_view detail, bool value,
                   bool enabled = true);
    bool checkbox(const std::string& id, const Rect& r, std::wstring_view label, bool value);
    int segmented(const std::string& id, const Rect& r, const std::vector<std::wstring>& labels, int current,
                  bool enabled = true);
    // A horizontal slider from 0 to 1, in steps of 1%; returns true when the value changed.
    bool slider(const std::string& id, const Rect& r, float& value, bool enabled = true);
    // Returns true when Enter is pressed inside the field.
    bool textInput(const std::string& id, const Rect& r, std::wstring& value, const TextOptions& options);
    void tooltip(const Rect& r, std::wstring_view text);
    void card(const Rect& r, float radius = 26);
    // The keyboard's ring around a control that is drawn outside this class (see clicked).
    void focusMark(const std::string& id, const Rect& r, float radius) {
        if (focus_ == id) focusRing(r, radius);
    }

    // Vertical scrolling region. Returns the current offset; call endScroll with the
    // total content height.
    float beginScroll(const std::string& id, const Rect& viewport);
    void endScroll(float contentHeight);
    // The next frame shows the end of the region (the offset is clamped there).
    void scrollToEnd(const std::string& id) { scrolls_[id] = 1e9f; }

    // While a popup is open, widgets underneath it ignore the mouse.
    void setPopup(const Rect& r) { popup_ = r, havePopup_ = true; }
    // A dialog over `r`: besides the mouse, the keyboard cannot reach what lies behind.
    void setModal(const Rect& r) { setPopup(r), modal_ = true; }
    void enterPopup() { inPopup_ = true; }
    void leavePopup() { inPopup_ = false; }

    // The pointer shape requested by the content under the mouse in the current frame.
    void setCursor(HCURSOR cursor) { cursor_ = cursor; }
    HCURSOR cursor() const { return cursor_; }
    void focus(const std::string& id) { focus_ = id; }
    void clearFocus() { focus_.clear(); }
    bool textFocused() const { return textFocus_; }
    bool isInteractive(float x, float y) const;
    void defer(std::function<void()> action) { actions_.push_back(std::move(action)); }
    std::vector<std::function<void()>> takeActions() { return std::exchange(actions_, {}); }
    void animate() { animating_ = true; }
    // Tells that an action is reserved to the person at this computer.
    void refuse();
    bool animating() const { return animating_; }

private:
    struct Edit {
        size_t caret = 0, anchor = 0;
        float scroll = 0;
    };
    bool focusable(const std::string& id, const Rect& r);
    void focusRing(const Rect& r, float radius);
    void edit(Edit& e, std::wstring& value, const TextOptions& options);

    std::string active_, focus_;
    HCURSOR cursor_ = LoadCursorW(nullptr, IDC_ARROW);
    bool keyboardNav_ = false;
    bool textFocus_ = false;
    bool animating_ = false;
    std::vector<std::string> order_;
    std::vector<Rect> interactive_;
    std::vector<Rect> clips_;
    Rect popup_{};
    bool havePopup_ = false, inPopup_ = false, modal_ = false;
    std::map<std::string, Edit> edits_;
    std::map<std::string, float> scrolls_, contentHeights_;
    std::vector<std::pair<std::string, Rect>> scrollStack_;
    uint64_t refusedUntil_ = 0;
    std::wstring tipText_;
    Rect tipAnchor_{};
    std::vector<std::function<void()>> actions_;
};

}  // namespace fd::ui
