#include "ui/panels.h"

#include <shellapi.h>

#include <algorithm>
#include <ctime>
#include <thread>

#include "ui/app.h"
#include "ui/strings.h"

namespace fd::ui {

using namespace theme;

void ChatPanel::draw(Ui& ui, const Rect& area, SessionBase& session) {
    Canvas& c = ui.c;
    Rect body = area;
    Rect compose = body.takeBottom(48, 10);
    const auto messages = session.chat();
    session.markChatRead();

    const std::string id = "chat.log";
    const float offset = ui.beginScroll(id, body);
    float y = body.y - offset + 4;
    if (messages.empty())
        c.text(tr(L"Nessun messaggio. Scrivi qui sotto.", L"No messages yet. Type below."),
               {body.x, body.y + 20, body.w, 50}, {13, Weight::Light, kTextDim, Align::Center, Align::Start, true});
    for (const ChatMessage& m : messages) {
        const std::wstring text = widen(m.text);
        const float maxText = body.w * 0.82f - 28;
        const float w = std::min(maxText, std::max(40.0f, c.textWidth(text, 13.5f) + 2));
        const float h = c.textHeight(text, w, 13.5f) + 18;
        const Rect bubble{m.mine ? body.right() - w - 36 : body.x, y, w + 28, h};
        c.fill(bubble, m.mine ? Color(kBlue) : kChipHover, 17);
        c.text(text, bubble.inset(14, 9), {13.5f, Weight::Regular, kText, Align::Start, Align::Start, true});
        std::tm local{};
        const time_t t = static_cast<time_t>(m.time);
        localtime_s(&local, &t);
        wchar_t clock[8];
        wcsftime(clock, 8, L"%H:%M", &local);
        c.text(clock, {m.mine ? body.right() - 70 : body.x + 8, bubble.bottom() + 1, 60, 16},
               {10.5f, Weight::Light, kTextDim, m.mine ? Align::End : Align::Start});
        y = bubble.bottom() + 24;
    }
    const float content = y + offset - body.y;
    ui.endScroll(content);
    if (messages.size() != count_) {
        count_ = messages.size();
        ui.scrollToEnd(id);  // follow new messages
        InvalidateRect(ui.window, nullptr, FALSE);
    }

    c.fill(compose, Color(kBlack, 0.28f), 24);
    Rect row = compose.inset(4);
    const Rect send = row.takeRight(40, 4);
    TextOptions o;
    o.placeholder = tr(L"Scrivi un messaggio…", L"Write a message…");
    o.maxLength = 1000;
    o.size = 14;
    const bool enter = ui.textInput("chat.input", row, text_, o);
    const bool click = ui.iconButton("chat.send", send, icon::kArrowUp, tr(L"Invia", L"Send"), ButtonKind::Primary,
                                     !text_.empty());
    if ((enter || click) && !text_.empty()) {
        session.sendChat(narrow(text_));
        text_.clear();
        InvalidateRect(ui.window, nullptr, FALSE);
    }
}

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

void FilesPanel::draw(Ui& ui, const Rect& area, const std::shared_ptr<SessionBase>& session, bool allowed,
                      HWND owner) {
    Canvas& c = ui.c;
    auto manager = session->transfers();
    Rect body = area;
    if (!manager || !allowed) {
        c.stroke(body.inset(2), kLineStrong, 20, 1, true);
        c.text(tr(L"Il trasferimento di file non è consentito in questa sessione.",
                  L"File transfer is not allowed in this session."),
               body.inset(24), {13.5f, Weight::Light, kTextSoft, Align::Center, Align::Center, true});
        return;
    }
    if (viewer_) {
        const int tab = ui.segmented("files.tab", body.takeTop(38, 10),
                                     {tr(L"Trasferimenti", L"Transfers"), tr(L"PC remoto", L"Remote PC")}, tab_);
        if (tab != tab_) {
            tab_ = tab;
            selected_.clear();
            if (tab_ == 1) manager->browse(browsing_);
            InvalidateRect(ui.window, nullptr, FALSE);
        }
    }
    if (tab_ == 1) {
        browser(ui, body, *manager);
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

void FilesPanel::browser(Ui& ui, Rect area, files::TransferManager& manager) {
    Canvas& c = ui.c;
    const files::RemoteListing listing = manager.listing();
    Rect head = area.takeTop(34, 8);
    const bool atRoot = listing.path.empty();
    auto open = [&](const std::string& path) {
        browsing_ = path;
        selected_.clear();
        manager.browse(path);
    };
    if (ui.iconButton("browse.up", head.takeLeft(34, 8), icon::kArrowLeft, tr(L"Indietro", L"Back"),
                      ButtonKind::Ghost, !atRoot))
        open(listing.parent);
    if (ui.iconButton("browse.reload", head.takeRight(34, 8), icon::kRefresh, tr(L"Aggiorna", L"Refresh")))
        manager.browse(browsing_);
    c.text(atRoot ? tr(L"Computer remoto", L"Remote computer") : widen(listing.path), head, {12.5f, Weight::Medium});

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
            ui.defer([this, path, &manager] {
                browsing_ = path;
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

    std::wstring text = tr(L"Scarica selezionati", L"Download selected");
    if (!selected_.empty()) text += L" (" + std::to_wstring(selected_.size()) + L")";
    if (ui.button("browse.download", action, text, ButtonKind::Primary, icon::kDownload, !selected_.empty())) {
        manager.download({selected_.begin(), selected_.end()});
        selected_.clear();
        tab_ = 0;
        InvalidateRect(ui.window, nullptr, FALSE);
    }
}

}  // namespace fd::ui
