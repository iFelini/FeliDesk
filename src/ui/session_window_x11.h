// The window showing a remote computer, on Linux: the picture of its screen (drawn with Cairo), and the
// forwarding of mouse and keyboard. What is drawn over the picture (toolbar, choices, panels, pointers)
// is the same as on Windows: ui/session_views.cpp.
#pragma once
#include <optional>

#include "input/keyboard.h"
#include "session/viewer_session.h"
#include "ui/panels.h"
#include "ui/pointer_use.h"

namespace fd::ui {

inline constexpr float kPanelWidth = 360;  // the chat and the files, beside the picture
// no pointer at all over the picture
inline HCURSOR hiddenCursor() { return IDC_NONE; }

// Two pointers share the remote screen: each has its colour.
inline constexpr uint32_t kMyPointer = 0x2F7BFF;     // yours: blue
inline constexpr uint32_t kOwnerPointer = 0xFF8A4C;  // the owner's: orange

// A pointer picture (BGRA, straight alpha) in a colour: what was light takes the colour and
// what was dark turns white, so any shape keeps its outline.
Bytes tintPointer(const Bytes& pixels, uint32_t rgb, float opacity = 1.0f);

class SessionWindow : public Window {
public:
    explicit SessionWindow(std::shared_ptr<ViewerSession> session);
    ~SessionWindow() override;
    void open();
    void refresh();  // engine state changed
    void detach();   // stop receiving callbacks before the window goes away
    const std::shared_ptr<ViewerSession>& session() const { return session_; }
    Rect toolbarRect() const;  // where the toolbar, or the pill it folds into, is

protected:
    void draw(Ui& ui) override;
    void presented() override;
    void onClose() override;
    bool onRaw(void* xevent) override;
    bool wantsRawKeys() override;
    int everyRound() override;
    bool acceptsDrop() override;
    void onDrop(const std::vector<std::wstring>& paths) override;

private:
    enum class Panel { None, Chat, Files };
    enum class Popup { None, Monitors, Quality, Keys, Audio };

    void paintVideo(Ui& ui, const ViewerSnapshot& s);
    void toolbar(Ui& ui, const ViewerSnapshot& s);
    // Dragging the toolbar by any part that is not a button.
    void moveToolbar(Ui& ui);
    void holdToolbar(Ui& ui);
    void grip(Ui& ui, float x, float cy);
    bool barHeld_ = false, barMoved_ = false;
    float barHoldX_ = 0, barHoldY_ = 0, barPressX_ = 0, barPressY_ = 0;
    int barItems_ = 11;
    void popup(Ui& ui, const ViewerSnapshot& s);
    void audioPopup(Ui& ui, Rect in, const ViewerSnapshot& s);
    float mixerHeight(const ViewerSnapshot& s) const;
    void syncAudio(const ViewerSnapshot& s, bool mouseDown);
    void sidePanel(Ui& ui);
    void statsCard(Ui& ui, const ViewerSnapshot& s);
    void overlay(Ui& ui, const ViewerSnapshot& s);
    void setFullscreen(bool on);
    void togglePanel(Panel panel);
    void screenshot();
    void sendKeys(const std::vector<UINT>& keys);
    bool overChrome(float x, float y) const;
    bool toNormalized(float x, float y, uint16_t& nx, uint16_t& ny) const;
    void releaseRemoteInput();
    // What is held on the other computer must end even when the release never reaches this window (the
    // desktop took the mouse or the keyboard meanwhile, a connection dropped): what this window believes
    // held is compared with what the X server says is held.
    void syncControl();                              // control gained or lost: nothing is held from before
    void checkButtons(unsigned state, float x, float y);  // against the button mask of an X event
    void checkHeld();                                // buttons and keys, asked of the server now
    void releaseButton(unsigned button, float x, float y);
    void sendPendingMove();
    // Whether the keys go by their place on the keyboard: asked for, or both computers read them alike.
    // Else each computer keeps its own layout, and what is written here travels as characters.
    bool positional();
    input::LocalKey localKey(void* xevent);  // a key press, with what this keyboard says of it
    void send(const std::vector<InputEvent>& events);
    HCURSOR remoteCursor(const video::CursorState& cursor, bool paused);
    void pointers(Ui& ui, const ViewerSnapshot& s);
    bool cursorPaused_ = false;
    int restX_ = 0, restY_ = 0;  // only watching: where the owner's pointer rests
    uint64_t restSince_ = 0;

    std::shared_ptr<ViewerSession> session_;
    ChatPanel chat_;
    FilesPanel files_{true};
    Panel panel_ = Panel::None;
    Popup popup_ = Popup::None;
    bool mixerOpen_ = false;     // the list of applications is unfolded
    bool watchingApps_ = false;  // the other computer is telling which applications play
    bool audioDirty_ = false;    // listening choices not saved yet
    bool collapsed_ = false;
    bool stats_ = false;
    bool fullscreen_ = false;
    bool detached_ = false;
    Rect video_{};  // where the picture is drawn, in DIPs
    std::vector<Rect> chrome_;
    int remoteW_ = 0, remoteH_ = 0;
    video::PictureTimes drawn_;  // the picture of the frame being drawn, for the measure of the delay
    uint64_t lastMove_ = 0;
    std::optional<InputEvent> pendingMove_;  // a movement held back by the pace of sending: the latest
    unsigned uiButtons_ = 0;    // buttons pressed over the interface of the window (their release is for it too)
    unsigned buttonsDown_ = 0;  // buttons held on the other computer, as bits of the X numbers
    input::KeyboardSender keyboard_;  // what the keys send, and which are held over there
    uint32_t myLayout_ = 0;           // the layout in use here, asked of the X server now and then
    uint64_t layoutAt_ = 0;
    bool controlling_ = false;
    uint64_t checkedAt_ = 0;  // when what is held was last compared with the server's account
    HCURSOR cursor_ = 0;        // the remote pointer's shape, made here
    uint64_t cursorSerial_ = 0;
    bool physicalKeys_ = false;
    ViewerState seenState_ = ViewerState::Connecting;
    int seenUnread_ = 0;
    std::wstring toast_;
    uint64_t toastUntil_ = 0;
};

}  // namespace fd::ui
