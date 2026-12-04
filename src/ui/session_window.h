// The window showing a remote computer: GPU rendered video, the collapsible toolbar,
// side panels and the forwarding of mouse and keyboard.
#pragma once
#ifndef _WIN32
#include "ui/session_window_x11.h"
#else
#include "input/keyboard.h"
#include "ui/pointer_use.h"
#include "session/viewer_session.h"
#include "ui/panels.h"
#include "ui/system_pointer.h"
#include "video/convert.h"

namespace fd::ui {

inline constexpr float kPanelWidth = 360;  // the chat and the files, beside the picture
// no pointer at all over the picture
inline HCURSOR hiddenCursor() { return nullptr; }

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
    bool drawUnderlay(ID3D11Texture2D* backBuffer) override;
    void onClose() override;
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) override;

private:
    enum class Panel { None, Chat, Files };
    enum class Popup { None, Monitors, Quality, Keys, Audio };

    void attachOutput();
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
    bool forwardMouse(UINT message, WPARAM wParam, LPARAM lParam);
    bool overChrome(float x, float y) const;
    bool toNormalized(float x, float y, uint16_t& nx, uint16_t& ny, bool clampInside) const;
    void releaseRemoteInput();
    void installKeyboardHook(bool on);
    static LRESULT CALLBACK keyboardProc(int code, WPARAM wParam, LPARAM lParam);
    bool onRemoteKey(const KBDLLHOOKSTRUCT& key, bool down);
    HCURSOR remoteCursor(const video::CursorState& cursor, bool paused);
    void pointers(Ui& ui, const ViewerSnapshot& s);
    bool cursorPaused_ = false;
    uint64_t seenOwner_ = 0;
    int restX_ = 0, restY_ = 0;  // only watching: where the owner's pointer rests
    uint64_t restSince_ = 0;

    std::shared_ptr<ViewerSession> session_;
    std::shared_ptr<std::atomic<bool>> framePending_ = std::make_shared<std::atomic<bool>>(false);
    std::unique_ptr<video::Converter> converter_;
    std::unique_ptr<video::GpuHurry> hurry_;  // drawing goes ahead of what else keeps the card busy
    uint64_t deviceGeneration_ = 0;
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
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    Rect video_{};  // picture area in DIPs
    std::vector<Rect> chrome_;
    int remoteW_ = 0, remoteH_ = 0;
    unsigned buttonsDown_ = 0;
    HCURSOR cursor_ = nullptr;
    uint64_t cursorSerial_ = 0;
    uint64_t seenShape_ = 0;  // last pointer state that required a redraw
    bool seenVisible_ = false;
    HHOOK hook_ = nullptr;
    input::KeyboardSender keyboard_;
    bool physicalKeys_ = false;  // copy of the preference, read from the keyboard hook
    std::wstring toast_;
    uint64_t toastUntil_ = 0;
    std::wstring title_;
    int seenUnread_ = 0;
};

}  // namespace fd::ui
#endif  // _WIN32
