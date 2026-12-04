#include "ui/strings.h"

#include <atomic>
#include <cstdlib>
#include <cwctype>
#include <string_view>
#include <ctime>

#include "core/util.h"
#include "ui/uicompat.h"

namespace fd::ui {

namespace {
std::atomic<bool> gItalian{true};
}

void setLanguage(const std::string& code) {
    if (code == "it")
        gItalian = true;
    else if (code == "en")
        gItalian = false;
    else
#ifdef _WIN32
        gItalian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_ITALIAN;
#else
    {
        // the language of the desktop: LC_ALL, LC_MESSAGES, LANG ("it_IT.UTF-8")
        const char* l = std::getenv("LC_ALL");
        if (!l || !*l) l = std::getenv("LC_MESSAGES");
        if (!l || !*l) l = std::getenv("LANG");
        gItalian = l && std::string_view(l).substr(0, 2) == "it";
    }
#endif
}

bool italian() { return gItalian; }

std::wstring formatId(const std::string& id) {
    std::wstring w = widen(id);
    if (w.size() == 9) return w.substr(0, 3) + L" " + w.substr(3, 3) + L" " + w.substr(6);
    return w;
}

std::wstring formatCode(const std::string& code) {
    std::wstring w = widen(code);
    if (w.size() == 6) return w.substr(0, 3) + L" " + w.substr(3);
    return w;
}

std::wstring formatBytes(double bytes) {
    static const wchar_t* units[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    int u = 0;
    while (bytes >= 1024 && u < 4) {
        bytes /= 1024;
        ++u;
    }
    wchar_t buf[32];
    swprintf_s(buf, u == 0 || bytes >= 100 ? L"%.0f %ls" : L"%.1f %ls", bytes, units[u]);
    return buf;
}

std::wstring formatDuration(uint64_t s) {
    wchar_t buf[32];
    if (s >= 3600)
        swprintf_s(buf, L"%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
    else
        swprintf_s(buf, L"%02llu:%02llu", s / 60, s % 60);
    return buf;
}

std::wstring formatWhen(int64_t t) {
    if (t <= 0) return tr(L"mai", L"never");
    const int64_t age = unixSeconds() - t;
    if (age < 90) return tr(L"adesso", L"just now");
    if (age < 3600) return std::to_wstring(age / 60) + tr(L" min fa", L" min ago");
    if (age < 86400) return std::to_wstring(age / 3600) + tr(L" ore fa", L" h ago");
    std::tm local{};
    const time_t tt = static_cast<time_t>(t);
    localtime_s(&local, &tt);
    wchar_t buf[32];
    wcsftime(buf, 32, italian() ? L"%d/%m/%Y" : L"%Y-%m-%d", &local);
    return buf;
}

std::wstring initials(const std::string& name) {
    const std::wstring w = widen(name);
    std::wstring out;
    bool start = true;
    for (wchar_t ch : w) {
        if (iswalnum(ch)) {
            if (start && out.size() < 2) out += static_cast<wchar_t>(towupper(ch));
            start = false;
        } else {
            start = true;
        }
    }
    return out.empty() ? L"PC" : out;
}

std::wstring endReasonText(const std::string& r) {
    if (r == "local") return tr(L"Hai chiuso la sessione.", L"You closed the session.");
    if (r == "closed" || r == "remote")
        return tr(L"Il computer remoto ha chiuso la sessione.", L"The remote computer closed the session.");
    if (r == "declined") return tr(L"La richiesta è stata rifiutata.", L"The request was declined.");
    if (r == "busy")
        return tr(L"Il computer remoto è già impegnato in un'altra sessione.",
                  L"The remote computer is already in another session.");
    if (r == "disabled")
        return tr(L"Il computer remoto non accetta connessioni in entrata.",
                  L"The remote computer does not accept incoming connections.");
    if (r == "offline")
        return tr(L"Il computer non è in linea. Controlla l'ID e che usiate lo stesso server.",
                  L"That computer is offline. Check the ID and that you both use the same server.");
    if (r == "noanswer") return tr(L"Il computer remoto non risponde.", L"The remote computer is not answering.");
    if (r == "network")
        return tr(L"Impossibile stabilire il collegamento diretto. Attivate il relay sul server (vedi guida).",
                  L"A direct link could not be established. Enable the relay on the server (see the guide).");
    if (r == "lost") return tr(L"Collegamento interrotto.", L"The connection was lost.");
    if (r == "timeout") return tr(L"Nessuna risposta entro il tempo limite.", L"No answer within the time limit.");
    if (r == "badcode") return tr(L"Codice temporaneo errato.", L"Wrong temporary code.");
    if (r == "badpassword") return tr(L"Password errata.", L"Wrong password.");
    if (r == "nopassword")
        return tr(L"Il computer remoto non consente l'accesso con password.",
                  L"The remote computer does not allow password access.");
    if (r == "locked")
        return tr(L"Troppi tentativi errati: il computer remoto è temporaneamente bloccato.",
                  L"Too many wrong attempts: the remote computer is temporarily locked.");
    if (r == "keymismatch")
        return tr(L"ATTENZIONE: la chiave di sicurezza di questo ID è cambiata. Se il tuo amico ha reinstallato "
                  L"FeliDesk, elimina il dispositivo dall'elenco e riprova; altrimenti non connetterti.",
                  L"WARNING: the security key for this ID has changed. If your friend reinstalled FeliDesk, remove "
                  L"the device from the list and retry; otherwise do not connect.");
    if (r == "mitm")
        return tr(L"Verifica di sicurezza fallita: connessione interrotta.",
                  L"Security verification failed: connection aborted.");
    if (r == "version")
        return tr(L"Le due versioni di FeliDesk non sono compatibili. Aggiornate entrambe.",
                  L"The two FeliDesk versions are not compatible. Update both.");
    if (r == "clock")
        return tr(L"L'orologio di uno dei due computer è sbagliato. Sincronizzate data e ora.",
                  L"One of the computers has the wrong clock. Synchronise date and time.");
    return tr(L"La sessione è terminata per un errore.", L"The session ended because of an error.");
}

std::wstring connectErrorText(const std::string& e) {
    if (e == "badid") return tr(L"L'ID remoto è composto da 9 cifre.", L"The remote ID has 9 digits.");
    if (e == "self") return tr(L"Questo è l'ID di questo computer.", L"That is the ID of this computer.");
    if (e == "serveroffline")
        return tr(L"Non sei collegato al server di rendezvous.", L"You are not connected to the rendezvous server.");
    if (e == "toomany") return tr(L"Troppe sessioni aperte.", L"Too many open sessions.");
    return widen(e);
}

std::wstring serverErrorText(const std::string& e) {
    if (e == "key") return tr(L"Chiave del server errata.", L"Wrong server key.");
    if (e == "idtaken")
        return tr(L"Il tuo ID risulta già usato da un'altra chiave su questo server.",
                  L"Your ID is already in use by a different key on this server.");
    if (e == "rate") return tr(L"Troppi tentativi: riprovo tra poco.", L"Too many attempts: retrying shortly.");
    return tr(L"Server non raggiungibile. Riprovo automaticamente.", L"Server unreachable. Retrying automatically.");
}

std::wstring transferErrorText(const std::string& e) {
    if (e == "denied") return tr(L"Non consentito", L"Not allowed");
    if (e == "space") return tr(L"Spazio su disco insufficiente", L"Not enough disk space");
    if (e == "read") return tr(L"Impossibile leggere il file", L"Cannot read the file");
    if (e == "write") return tr(L"Impossibile scrivere il file", L"Cannot write the file");
    if (e == "hash") return tr(L"Verifica di integrità fallita", L"Integrity check failed");
    if (e == "toomany") return tr(L"Troppi elementi (massimo 5000)", L"Too many items (5000 at most)");
    if (e == "lost") return tr(L"Collegamento interrotto", L"Connection lost");
    return tr(L"Trasferimento non riuscito", L"Transfer failed");
}

}  // namespace fd::ui
