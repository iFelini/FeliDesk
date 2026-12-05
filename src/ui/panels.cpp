#include "ui/panels.h"

#ifdef _WIN32
#include <shellapi.h>
#endif

#include <algorithm>
#include <ctime>
#include <thread>

#include "files/share.h"
#include "ui/app.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

Permissions presetPermissions(PermissionPreset preset) {
    // view, control, audio, files, clipboard, shared
    switch (preset) {
        case PermissionPreset::Full: return {true, true, true, false, true, true};
        case PermissionPreset::View: return {true, false, true, false, false, false};
        default: return {true, true, false, false, true, false};
    }
}

PermissionPreset presetOf(const Permissions& p) {
    for (auto preset : {PermissionPreset::Full, PermissionPreset::View, PermissionPreset::Control})
        if (p == presetPermissions(preset)) return preset;
    return PermissionPreset::Custom;
}

void PermissionsPanel::draw(Ui& ui, Rect area, Permissions& p, std::wstring_view stopHint) {
    Canvas& c = ui.c;
    if (presetOf(p) == PermissionPreset::Custom) custom_ = p;
    const int selected = static_cast<int>(onCustom_ ? PermissionPreset::Custom : presetOf(p));
    Rect body = area.inset(14, 0);
    body.takeTop(12);

    const Rect tabs = body.takeTop(36, 10);
    c.fill(tabs, Color(0x27252B), 18);
    const std::wstring labels[] = {tr(L"Completo", L"Full"), tr(L"Solo guardare", L"View only"),
                                   tr(L"Con controllo", L"With control"), tr(L"Personalizzato", L"Custom")};
    // each tab as wide as its words, the room left shared equally
    Rect row = tabs.inset(3);
    float natural[4], sum = 0;
    for (int i = 0; i < 4; ++i)
        sum += natural[i] = c.textWidth(labels[i], 12.5f, Weight::Medium) + (i == 0 ? 20.0f : 0.0f);
    const float extra = (row.w - sum) / 4;
    for (int i = 0; i < 4; ++i) {
        const Rect r = row.takeLeft(natural[i] + extra);
        const std::string id = "ind.preset#" + std::to_string(i);
        if (ui.clicked(id, r)) {
            const auto preset = static_cast<PermissionPreset>(i);
            onCustom_ = preset == PermissionPreset::Custom;
            if (!onCustom_)
                p = presetPermissions(preset);
            else if (custom_)
                p = *custom_;
            else
                custom_ = p;
        }
        const bool on = i == selected;
        if (on)
            c.fill(r, Color(0xF2F1F4), 15);
        else if (ui.hovered(r))
            c.fill(r, Color(kWhite, 0.06f), 15);
        const Color colour(on ? 0x1B1A1E : 0xBCB9C4);
        const Weight weight = on ? Weight::Medium : Weight::Regular;
        if (i == 0) {
            const float tw = c.textWidth(labels[i], 12.5f, weight);
            const float x = r.cx() - (tw + 20) / 2;
            c.path(icon::kShield, {x, r.cy() - 7.5f, 15, 15}, colour, 1.5f);
            c.text(labels[i], {x + 20, r.y, tw + 2, r.h}, {12.5f, weight, colour});
        } else {
            c.text(labels[i], r, {12.5f, weight, colour, Align::Center});
        }
        ui.focusMark(id, r, 15);
    }

    const Rect grid = body.takeTop(136, 10);
    const float width = (grid.w - 16) / 3;
    int index = 0;
    auto tile = [&](const char* id, const char* iconPath, const wchar_t* text, bool& value) {
        const Rect r{grid.x + (index % 3) * (width + 8), grid.y + (index / 3) * 72.0f, width, 64};
        ++index;
        const bool flipped = ui.clicked(id, r);
        if (flipped) {
            value = !value;
            onCustom_ = false;
            if (presetOf(p) == PermissionPreset::Custom) custom_ = p;
        }
        c.fill(r, Color(value ? 0x172A4D : 0x242228), 14);
        c.stroke(r, Color(value ? 0x3D94FF : ui.hovered(r) ? 0x6A6772 : 0x302E35), 14, 1.5f);
        const Color words(value ? 0xFFFFFF : 0x77747E);
        c.path(iconPath, {r.x + 12, r.y + 11, 19, 19}, Color(value ? 0x7AB8FF : 0x77747E), 1.5f);
        c.text(text, {r.x + 12, r.y + 36, r.w - 20, 18}, {13, Weight::Regular, words});
        ui.focusMark(id, r, 14);
    };
    tile("ind.p.view", icon::kMonitor, tr(L"Schermo", L"Screen"), p.view);
    tile("ind.p.control", icon::kCursor, tr(L"Mouse e tastiera", L"Mouse and keyboard"), p.control);
    tile("ind.p.audio", icon::kVolume, tr(L"Audio", L"Audio"), p.audio);
    tile("ind.p.clip", icon::kClipboard, tr(L"Appunti", L"Clipboard"), p.clipboard);
    tile("ind.p.shared", icon::kFolder, tr(L"Cartella condivisa", L"Shared folder"), p.shared);
    tile("ind.p.files", icon::kFile, tr(L"Tutti i file", L"All files"), p.files);

    const Rect foot = body.takeTop(18).inset(3, 0);
    c.text(p.files ? tr(L"Attenzione: può leggere e modificare i tuoi file",
                        L"Warning: your files can be read and changed")
                   : tr(L"Le modifiche valgono subito", L"Changes apply immediately"),
           foot, {11.5f, Weight::Regular, Color(p.files ? 0xF2B84B : 0xA5A2AD)});
    c.text(stopHint, foot, {11.5f, Weight::Regular, Color(0xA5A2AD), Align::End});
}

void ChatPanel::attach(const std::shared_ptr<SessionBase>& session, const std::vector<std::wstring>& paths) {
    if (!session) return;
    size_t refused = 0;
    for (size_t i = 0; i < paths.size() && i < 10; ++i)
        if (!session->sendChatFile(paths[i])) ++refused;
    if (refused) MessageBeep(MB_ICONWARNING);
}

// One attachment bubble: preview for pictures, state and actions. Returns its bottom edge.
float ChatPanel::attachment(Ui& ui, const Rect& body, float y, size_t index, const ChatMessage& m) {
    Canvas& c = ui.c;
    using files::TransferState;
    const auto manager = m.source.lock();
    files::TransferInfo info;
    bool known = false;
    if (manager)
        for (const auto& t : manager->transfers())
            if (t.id == m.file && t.outgoing == m.mine) {
                info = t;
                known = true;
            }
    const bool complete = known && info.state == TransferState::Completed;
    const std::wstring name = widen(m.text);
    const std::string key = "attach." + std::to_string(index);
    const float width = std::min(260.0f, body.w * 0.82f);
    // a picture shows as soon as there is a complete copy on this computer
    float pw = 0, ph = 0;
    const std::wstring file = known ? info.file.wstring() : std::wstring();
    const bool preview = !file.empty() && files::isPicture(info.file) && (m.mine || complete) &&
                         c.pictureSize(file, pw, ph);
    if (preview) {
        const float k = std::min({(width - 16) / pw, 180.0f / ph, 1.0f});
        pw *= k;
        ph *= k;
    }
    const bool offered = known && !m.mine && info.state == TransferState::Offered;
    const bool openable = complete && !m.mine;
    const float height = (preview ? ph + 8 : 0) + 56 + (offered ? 40.0f : openable ? 22.0f : 0.0f);
    const Rect bubble{m.mine ? body.right() - width - 8 : body.x, y, width, height};
    c.fill(bubble, m.mine ? Color(kBlue, 0.85f) : kChipHover, 17);
    Rect in = bubble.inset(8, 8);
    if (preview) {
        const Rect image{in.x + (in.w - pw) / 2, in.y, pw, ph};
        c.picture(file, image, 12);
        in.takeTop(ph, 8);
        if (ui.clicked(key + ".view", image)) {
            const fs::path path = info.file;
            ui.defer([path] { App::openPath(path); });
        }
    }
    Rect head = in.takeTop(40, 0);
    c.path(files::isPicture(fs::path(name)) ? icon::kCamera : icon::kFile, {head.x + 4, head.y + 10, 20, 20}, kText,
           1.5f);
    c.text(name, {head.x + 34, head.y + 2, head.w - 34, 19}, {13, Weight::Medium});
    std::wstring status = formatBytes(static_cast<double>(m.size));
    if (!known) {
        status += tr(L"  ·  non più disponibile", L"  ·  no longer available");
    } else if (info.state == TransferState::Active || info.state == TransferState::Waiting ||
               info.state == TransferState::Verifying) {
        const int percent = info.total ? static_cast<int>(info.done * 100 / info.total) : 0;
        status += (m.mine ? tr(L"  ·  invio ", L"  ·  sending ") : tr(L"  ·  in arrivo ", L"  ·  receiving ")) +
                  std::to_wstring(percent) + L"%";
    } else if (info.state == TransferState::Offered) {
        status += m.mine ? tr(L"  ·  in attesa", L"  ·  waiting") : L"";
    } else if (info.state == TransferState::Failed) {
        status += L"  ·  " + transferErrorText(info.error);
    } else if (info.state == TransferState::Cancelled) {
        status += tr(L"  ·  non accettato", L"  ·  declined");
    }
    c.text(status, {head.x + 34, head.y + 21, head.w - 34, 16}, {11, Weight::Light, kTextSoft});
    if (offered) {
        Rect row = in.takeTop(34, 0);
        const float half = (row.w - 8) / 2;
        if (ui.button(key + ".accept", row.takeLeft(half, 8), tr(L"Salva", L"Save"), ButtonKind::Primary))
            manager->respond(m.file, true);
        if (ui.button(key + ".reject", row, tr(L"Rifiuta", L"Decline"), ButtonKind::Ghost))
            manager->respond(m.file, false);
    } else if (openable) {
        const Rect link = in.takeTop(18, 0).inset(34, 0);
        if (ui.clicked(key + ".open", link)) {
            const fs::path folder = info.destination;
            ui.defer([folder] { App::openPath(folder); });
        }
        c.text(tr(L"Apri cartella", L"Open folder"), link, {12, Weight::Medium, Color(0x8FB5FF)});
    }
    return bubble.bottom();
}

void ChatPanel::draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, HWND owner) {
    Canvas& c = ui.c;
    Rect body = area;
    Rect compose = body.takeBottom(48, 10);
    const auto messages = session->chat();
    session->markChatRead();

    const std::string id = "chat.log";
    const float offset = ui.beginScroll(id, body);
    float y = body.y - offset + 4;
    if (messages.empty())
        c.text(tr(L"Nessun messaggio. Scrivi qui sotto o trascina un file.",
                  L"No messages yet. Type below or drop a file."),
               {body.x, body.y + 20, body.w, 50}, {13, Weight::Light, kTextDim, Align::Center, Align::Start, true});
    for (size_t i = 0; i < messages.size(); ++i) {
        const ChatMessage& m = messages[i];
        float bottom;
        if (m.file) {
            bottom = attachment(ui, body, y, i, m);
        } else {
            const std::wstring text = widen(m.text);
            const float maxText = body.w * 0.82f - 28;
            const float w = std::min(maxText, std::max(40.0f, c.textWidth(text, 13.5f) + 2));
            const float h = c.textHeight(text, w, 13.5f) + 18;
            const Rect bubble{m.mine ? body.right() - w - 36 : body.x, y, w + 28, h};
            c.fill(bubble, m.mine ? Color(kBlue) : kChipHover, 17);
            c.text(text, bubble.inset(14, 9), {13.5f, Weight::Regular, kText, Align::Start, Align::Start, true});
            bottom = bubble.bottom();
        }
        std::tm local{};
        const time_t t = static_cast<time_t>(m.time);
        localtime_s(&local, &t);
        wchar_t clock[8];
        wcsftime(clock, 8, L"%H:%M", &local);
        c.text(clock, {m.mine ? body.right() - 70 : body.x + 8, bottom + 1, 60, 16},
               {10.5f, Weight::Light, kTextDim, m.mine ? Align::End : Align::Start});
        y = bottom + 24;
    }
    const float content = y + offset - body.y;
    ui.endScroll(content);
    // follow new messages, and pictures that grow when they finish arriving
    if (messages.size() != count_ || content > height_ + 0.5f) {
        count_ = messages.size();
        height_ = content;
        ui.scrollToEnd(id);
        InvalidateRect(ui.window, nullptr, FALSE);
    }

    c.fill(compose, Color(kBlack, 0.28f), 24);
    Rect row = compose.inset(4);
    const Rect send = row.takeRight(40, 4);
    const Rect clip = row.takeLeft(40, 4);
    if (ui.iconButton("attach.pick", clip, icon::kPaperclip, tr(L"Invia un file", L"Send a file"))) {
        std::weak_ptr<SessionBase> weak = session;
        ui.defer([weak, owner] {
            const auto picked = pickFiles(owner, false, true);
            if (auto s = weak.lock()) attach(s, picked);
        });
    }
    TextOptions o;
    o.placeholder = tr(L"Scrivi un messaggio…", L"Write a message…");
    o.maxLength = 1000;
    o.size = 14;
    const bool enter = ui.textInput("chat.input", row, text_, o);
    const bool click = ui.iconButton("chat.send", send, icon::kArrowUp, tr(L"Invia", L"Send"), ButtonKind::Primary,
                                     !text_.empty());
    if ((enter || click) && !text_.empty()) {
        session->sendChat(narrow(text_));
        text_.clear();
        InvalidateRect(ui.window, nullptr, FALSE);
    }
}

#ifdef _WIN32
std::vector<std::wstring> FilesPanel::droppedFiles(HDROP drop) {
    std::vector<std::wstring> out;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count && i < 1000; ++i) {
        std::wstring path(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');
        path.resize(DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size())));
        out.push_back(std::move(path));
    }
    DragFinish(drop);
    return out;
}
#endif

// Where this session's files are on this computer; a click opens it.
void FilesPanel::sessionBanner(Ui& ui, const Rect& r, const std::shared_ptr<SessionBase>& session) {
    Canvas& c = ui.c;
    const bool open = ui.clicked("session.open", r);
    c.fill(r, ui.hovered(r) ? kChipHover : Color(kBlue, 0.14f), 18);
    c.stroke(r, Color(kBlue, 0.55f), 18);
    c.path(icon::kFolder, {r.x + 14, r.cy() - 10, 20, 20}, Color(kBlue), 1.6f);
    c.text(tr(L"Cartella di questa sessione  ·  apri", L"Folder of this session  ·  open"),
           {r.x + 44, r.y + 7, r.w - 54, 19}, {13, Weight::Medium});
    c.text(widen(session->folderName()), {r.x + 44, r.y + 27, r.w - 54, 17}, {11, Weight::Light, kTextSoft});
    if (open) {
        std::weak_ptr<SessionBase> weak = session;
        ui.defer([weak] {
            if (auto s = weak.lock()) App::openPath(s->localFolder());
        });
    }
}

std::string FilesPanel::uploadTarget(const files::TransferManager& manager) const {
    if (tab_ != kShared) return {};
    const std::string path = manager.listing().path;
    return files::isSharedPath(path) ? path : std::string();
}

void FilesPanel::draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, bool allowed,
                      bool full, bool shared, HWND owner) {
    Canvas& c = ui.c;
    auto manager = session->transfers();
    Rect body = area;
    if (manager && (allowed || shared)) sessionBanner(ui, body.takeBottom(52, 10), session);
    if (manager && !allowed && shared) {
        // the controlled computer with only the shared folder: files go in through Explorer
        c.stroke(body.inset(2), kLineStrong, 20, 1, true);
        c.text(tr(L"Metti nella cartella di questa sessione i file da dare al tuo amico: li vede nella "
                  L"scheda Cartella condivisa. Quello che carica arriva lì.",
                  L"Put the files for your friend into this session's folder: they appear in the Shared "
                  L"folder tab. What gets uploaded arrives there."),
               body.inset(24), {13.5f, Weight::Light, kTextSoft, Align::Center, Align::Center, true});
        return;
    }
    if (!manager || !allowed) {
        c.stroke(body.inset(2), kLineStrong, 20, 1, true);
        c.text(tr(L"L'accesso ai file non è consentito in questa sessione.",
                  L"Access to files is not allowed in this session."),
               body.inset(24), {13.5f, Weight::Light, kTextSoft, Align::Center, Align::Center, true});
        return;
    }
    if (viewer_) {
        std::vector<int> tabs{kTransfers};
        std::vector<std::wstring> labels{tr(L"Trasferimenti", L"Transfers")};
        if (full) {
            tabs.push_back(kComputer);
            labels.push_back(tr(L"PC remoto", L"Remote PC"));
        }
        if (shared) {
            tabs.push_back(kShared);
            labels.push_back(tr(L"Cartella condivisa", L"Shared folder"));
        }
        // a permission taken away closes its tab
        const auto found = std::find(tabs.begin(), tabs.end(), tab_);
        const int current = found == tabs.end() ? 0 : static_cast<int>(found - tabs.begin());
        if (found == tabs.end()) tab_ = kTransfers;
        const int chosen = ui.segmented("files.tab", body.takeTop(38, 10), labels, current);
        if (chosen != current) {
            tab_ = tabs[chosen];
            selected_.clear();
            if (tab_ != kTransfers) manager->browse(tab_ == kShared ? sharePath_ : browsing_);
            InvalidateRect(ui.window, nullptr, FALSE);
        }
    }
    if (tab_ == kShared && steadyMs() - refreshed_ > 3000) {
        refreshed_ = steadyMs();
        manager->browse(sharePath_);
    }
    if (tab_ != kTransfers) {
        browser(ui, body, manager, owner);
        return;
    }
    // drop area and send buttons
    Rect drop = body.takeTop(112, 12);
    c.fill(drop, Color(kBlue, 0.08f), 22);
    c.stroke(drop, Color(kBlue, 0.7f), 22, 1.1f, true);
    Rect inner = drop.inset(12);
    c.text(tr(L"Trascina qui file o cartelle da inviare", L"Drop files or folders here to send them"),
           inner.takeTop(34, 8), {13, Weight::Light, kTextSoft, Align::Center});
    Rect buttons = inner.takeTop(38);
    const float half = (buttons.w - 8) / 2;
    const bool pickFile = ui.button("files.send", buttons.takeLeft(half, 8), tr(L"Invia file", L"Send files"),
                                    ButtonKind::Primary, icon::kFile);
    const bool pickFolder = ui.button("files.sendfolder", buttons, tr(L"Invia cartella", L"Send folder"),
                                      ButtonKind::Ghost, icon::kFolder);
    if (pickFile || pickFolder) {
        std::weak_ptr<SessionBase> weak = session;
        ui.defer([weak, pickFolder, owner] {
            const auto picked = pickFiles(owner, pickFolder, true);
            if (picked.empty()) return;
            if (auto s = weak.lock())
                if (auto m = s->transfers()) {
                    std::vector<fs::path> paths(picked.begin(), picked.end());
                    // listing a large folder takes a while: keep the interface responsive
                    std::thread([m, paths] { m->sendPaths(paths); }).detach();
                }
        });
    }
    transfers(ui, body, *manager, allowed);
}

void FilesPanel::transfers(Ui& ui, Rect area, files::TransferManager& manager, bool) {
    Canvas& c = ui.c;
    auto list = manager.transfers();
    std::erase_if(list, [](const auto& t) { return t.chat; });  // those live in the chat
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.id > b.id; });
    const float offset = ui.beginScroll("files.list", area);
    float y = area.y - offset;
    using files::TransferState;
    for (const auto& t : list) {
        const bool offered = !t.outgoing && t.state == TransferState::Offered;
        const Rect card{area.x, y, area.w - 6, offered ? 112.0f : 86.0f};
        y += card.h + 8;
        const std::string key = "transfer." + std::to_string(t.id);
        c.fill(card, kChip, 20);
        Rect in = card.inset(14, 10);
        Rect head = in.takeTop(20, 6);
        const bool live = t.state == TransferState::Waiting || t.state == TransferState::Offered ||
                          t.state == TransferState::Active || t.state == TransferState::Verifying;
        const Rect x = head.takeRight(24, 6);
        if (!offered && ui.iconButton(key + ".x", x.inset(0, -2), icon::kClose,
                                      live ? tr(L"Annulla", L"Cancel") : tr(L"Rimuovi", L"Remove"),
                                      ButtonKind::Ghost)) {
            if (live)
                manager.cancel(t.id);
            else
                manager.dismiss(t.id);
        }
        c.path(t.outgoing ? icon::kUpload : icon::kDownload, {head.x, head.y + 2, 16, 16}, Color(kBlue), 1.6f);
        std::wstring title = widen(t.label);
        if (t.files > 1) title += L"  (" + std::to_wstring(t.files) + tr(L" file)", L" files)");
        c.text(title, {head.x + 24, head.y, head.w - 24, head.h}, {13.5f, Weight::Medium});

        const float fraction = t.total ? static_cast<float>(static_cast<double>(t.done) / t.total)
                                       : (t.state == TransferState::Completed ? 1.0f : 0.0f);
        const Rect bar = in.takeTop(12, 8);
        c.fill(bar, Color(kWhite, 0.09f), 6);
        if (fraction > 0) {
            const Rect done{bar.x, bar.y, std::max(12.0f, bar.w * std::min(1.0f, fraction)), bar.h};
            const Color color(t.state == TransferState::Failed ? kDanger
                              : t.state == TransferState::Completed ? kSuccess : kBlue);
            c.fill(done, color, 6);
            if (live) c.stripes(done, 6, Color(kWhite, 0.18f));
        }
        std::wstring status;
        switch (t.state) {
            case TransferState::Waiting: status = tr(L"In coda", L"Queued"); break;
            case TransferState::Offered:
                status = offered ? tr(L"Il computer remoto vuole inviarti: ", L"The remote computer wants to send: ") +
                                       formatBytes(static_cast<double>(t.total))
                                 : tr(L"In attesa di conferma", L"Waiting for acceptance");
                break;
            case TransferState::Active:
                status = formatBytes(static_cast<double>(t.done)) + L" / " +
                         formatBytes(static_cast<double>(t.total)) + L"  ·  " + formatBytes(t.bytesPerSecond) + L"/s";
                break;
            case TransferState::Verifying: status = tr(L"Verifica SHA-256…", L"Verifying SHA-256…"); break;
            case TransferState::Completed:
                status = tr(L"Completato e verificato", L"Completed and verified") + std::wstring(L"  ·  ") +
                         formatBytes(static_cast<double>(t.total));
                break;
            case TransferState::Failed: status = transferErrorText(t.error); break;
            case TransferState::Cancelled: status = tr(L"Annullato", L"Cancelled"); break;
        }
        Rect foot = in.takeTop(18, 8);
        if (!t.outgoing && t.state == TransferState::Completed) {
            const std::wstring open = tr(L"Apri cartella", L"Open folder");
            const float w = c.textWidth(open, 12.5f, Weight::Medium) + 6;
            const Rect link = foot.takeRight(w, 6);
            if (ui.clicked(key + ".open", link)) {
                const fs::path dir = t.destination;
                ui.defer([dir] { App::openPath(dir); });
            }
            c.text(open, link, {12.5f, Weight::Medium, Color(0x8FB5FF), Align::End});
        }
        c.text(status, foot, {12, Weight::Light, t.state == TransferState::Failed ? Color(0xFF9A9E) : kTextSoft});
        if (offered) {
            Rect row = in.takeTop(32);
            const float half = (row.w - 8) / 2;
            if (ui.button(key + ".accept", row.takeLeft(half, 8), tr(L"Accetta", L"Accept"), ButtonKind::Primary))
                manager.respond(t.id, true);
            if (ui.button(key + ".reject", row, tr(L"Rifiuta", L"Decline"), ButtonKind::Ghost))
                manager.respond(t.id, false);
        }
    }
    ui.endScroll(y + offset - area.y);
}

void FilesPanel::browser(Ui& ui, Rect area, const std::shared_ptr<files::TransferManager>& shared, HWND owner) {
    files::TransferManager& manager = *shared;
    Canvas& c = ui.c;
    const bool sharedTab = tab_ == kShared;
    std::string& here = sharedTab ? sharePath_ : browsing_;
    files::RemoteListing listing = manager.listing();
    // the answer for the other tab may still be on screen while this one is on its way
    if (files::isSharedPath(listing.path) != sharedTab) {
        listing = {};
        listing.path = here;
    }
    // the shared folder has its own tab: it is not repeated among the computer's folders
    std::erase_if(listing.entries, [&](const auto& e) { return !sharedTab && e.path == files::kShareScheme; });
    Rect head = area.takeTop(34, 8);
    const bool atRoot = listing.path.empty();
    auto open = [&](const std::string& path) {
        here = path;
        selected_.clear();
        manager.browse(path);
    };
    if (ui.iconButton("browse.up", head.takeLeft(34, 8), icon::kArrowLeft, tr(L"Indietro", L"Back"),
                      ButtonKind::Ghost, sharedTab ? here.size() > files::kShareScheme.size() : !listing.top))
        open(listing.parent);
    if (ui.iconButton("browse.reload", head.takeRight(34, 8), icon::kRefresh, tr(L"Aggiorna", L"Refresh")))
        manager.browse(here);
    const bool inShare = files::isSharedPath(listing.path);
    std::wstring where = atRoot ? tr(L"Computer remoto", L"Remote computer") : widen(listing.path);
    if (inShare) {
        where = tr(L"Cartella condivisa", L"Shared folder");
        std::wstring below = widen(listing.path.substr(files::kShareScheme.size()));
        for (size_t at = 0; !below.empty() && at != std::wstring::npos;) {
            const size_t slash = below.find(L'/', at);
            where += L" › " + below.substr(at, slash == std::wstring::npos ? slash : slash - at);
            at = slash == std::wstring::npos ? slash : slash + 1;
        }
    }
    c.text(where, head, {12.5f, Weight::Medium});

    Rect action = area.takeBottom(42, 8);
    Rect view = area;
    const float offset = ui.beginScroll("browse.list:" + listing.path, view);
    float y = view.y - offset;
    if (listing.failed)
        c.text(tr(L"Cartella non accessibile.", L"This folder cannot be opened."), {view.x, view.y + 10, view.w, 30},
               {13, Weight::Light, kTextSoft, Align::Center});
    for (size_t i = 0; i < listing.entries.size(); ++i) {
        const auto& e = listing.entries[i];
        const Rect row{view.x, y, view.w - 6, 36};
        y += 38;
        if (row.bottom() < view.y || row.y > view.bottom()) continue;
        const std::string key = "browse." + std::to_string(i);
        const bool selected = selected_.contains(e.path);
        Rect parts = row.inset(8, 0);
        const Rect check = parts.takeLeft(22, 8);
        const bool toggled = ui.checkbox(key + ".sel", {check.x, check.y, 22, check.h}, L"", selected);
        const bool clicked = ui.clicked(key, parts);
        if (selected || ui.hovered(row)) c.fill(parts.inset(-4, 1), selected ? Color(kBlue, 0.16f) : kChip, 16);
        if (toggled || (clicked && !e.directory)) {
            if (selected)
                selected_.erase(e.path);
            else
                selected_.insert(e.path);
            InvalidateRect(ui.window, nullptr, FALSE);
        } else if (clicked) {
            const std::string path = e.path;
            ui.defer([this, path, &manager, sharedTab] {
                (sharedTab ? sharePath_ : browsing_) = path;
                selected_.clear();
                manager.browse(path);
            });
        }
        c.path(e.directory ? icon::kFolder : icon::kFile, {parts.x, row.cy() - 8, 16, 16},
               e.directory ? Color(kBlue) : kTextSoft, 1.5f);
        const float sizeW = e.directory ? 0.0f : 70.0f;
        c.text(widen(e.name), {parts.x + 24, row.y, parts.w - 24 - sizeW, row.h}, {13, Weight::Regular});
        if (!e.directory)
            c.text(formatBytes(static_cast<double>(e.size)), {parts.right() - sizeW, row.y, sizeW - 4, row.h},
                   {11.5f, Weight::Light, kTextDim, Align::End});
    }
    if (listing.truncated) {
        c.text(tr(L"Elenco limitato ai primi 1500 elementi.", L"Only the first 1500 items are shown."),
               {view.x, y, view.w, 24}, {11.5f, Weight::Light, kTextDim, Align::Center});
        y += 26;
    }
    ui.endScroll(y + offset - view.y);

    std::wstring text = inShare ? tr(L"Scarica", L"Download") : tr(L"Scarica selezionati", L"Download selected");
    if (!selected_.empty()) text += L" (" + std::to_wstring(selected_.size()) + L")";
    if (inShare) {
        const std::wstring upload = tr(L"Carica qui", L"Upload here");
        if (ui.button("browse.upload", action.takeLeft((action.w - 8) / 2, 8), upload, ButtonKind::Ghost,
                      icon::kUpload)) {
            std::weak_ptr<files::TransferManager> weak = shared;
            const std::string folder = listing.path;
            ui.defer([this, weak, folder, owner] {
                const auto picked = pickFiles(owner, false, true);
                auto m = weak.lock();
                if (!m || picked.empty()) return;
                std::vector<fs::path> paths(picked.begin(), picked.end());
                std::thread([m, paths, folder] { m->sendPaths(paths, false, folder); }).detach();
                tab_ = kTransfers;  // show the progress
                InvalidateRect(owner, nullptr, FALSE);
            });
        }
    }
    if (ui.button("browse.download", action, text, ButtonKind::Primary, icon::kDownload, !selected_.empty())) {
        manager.download({selected_.begin(), selected_.end()});
        selected_.clear();
        tab_ = kTransfers;
        InvalidateRect(ui.window, nullptr, FALSE);
    }
}

}  // namespace fd::ui
