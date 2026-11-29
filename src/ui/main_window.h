// The main window: this computer (ID and code), connecting to another one, the address
// book and the settings.
#pragma once
#include "session/engine.h"
#include "ui/changelog.h"
#include "ui/window.h"

namespace fd::ui {

enum class Page { Home, Devices, Settings };

class MainWindow : public Window {
public:
    void open();
    void prefill(const std::string& id);
    void showPage(Page page);
    void refresh();  // repaints only if something shown has changed
    // The news of the versions given; closing them marks the current version as seen.
    void showNews(std::vector<const ReleaseNotes*> news);
    void offerUpdate();  // asks whether to install the newer version now

protected:
    void draw(Ui& ui) override;
    void onClose() override;
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) override;

private:
    void chooseSharedFolder(Ui& ui);
    void updateBanner(Ui& ui, const Rect& r);
    void updates(Ui& ui, Rect& area);  // the block in the About page
    void requestUpdate();
    void newsDialog(Ui& ui, const Rect& area);
    void offerDialog(Ui& ui, const Rect& area);
    void closeNews();
    void closeOffer();
    std::vector<const ReleaseNotes*> news_;  // empty: no dialog
    bool offer_ = false, offerNever_ = false;
    uint64_t updateConfirmUntil_ = 0;  // an update during a session needs a second click
    void titleBar(Ui& ui, const Rect& bar);
    void home(Ui& ui, Rect area);
    void setupBanner(Ui& ui, const Rect& r);
    void thisComputer(Ui& ui, const Rect& r);
    float thisComputerHeight(float width) const;
    // `r` may be taller than needed; the content is then spaced out to fill it.
    void connectCard(Ui& ui, const Rect& r);
    float connectHeight() const;
    void deviceList(Ui& ui, const Rect& r);
    void devices(Ui& ui, Rect area);
    void settings(Ui& ui, Rect area);
    float general(Ui& ui, Rect area);
    float security(Ui& ui, Rect area);
    float networkPage(Ui& ui, Rect area);
    float videoPage(Ui& ui, Rect area);
    float about(Ui& ui, Rect area);
    void loadDrafts();
    void startConnection();
    void useInvite(const std::wstring& text);
    void toast(const std::wstring& text) { toast_ = text, toastUntil_ = steadyMs() + 2600; }

    Page page_ = Page::Home;
    int section_ = 0;
    // home
    std::wstring remoteId_, secret_, invite_;
    int method_ = 0;  // ask, code, password
    bool viewOnly_ = false;
    std::wstring connectError_;
    int filter_ = 0;  // all, favourites
    // devices
    std::string renaming_, confirmDelete_;
    std::wstring alias_;
    // settings drafts
    std::wstring deviceName_, password_, password2_, passwordError_;
    std::wstring serverInput_, keyInput_, portInput_, publicInput_, stunInput_, turnInput_, turnUser_, turnPassword_;
    std::wstring inviteInput_, networkMessage_;
    bool draftHost_ = false, draftRelay_ = true;
    bool detecting_ = false;
    std::vector<std::string> invites_;
    uint64_t invitesAt_ = 0;
    std::vector<std::string> encoders_;
    bool encodersKnown_ = false, hevcDecoder_ = false;
    std::wstring toast_;
    uint64_t toastUntil_ = 0;
    bool trayHintShown_ = false;
    std::string shown_;  // summary of the engine state at the last repaint
};

}  // namespace fd::ui
