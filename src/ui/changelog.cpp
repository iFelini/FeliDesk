#include "ui/changelog.h"

#include "update/updater.h"

namespace fd::ui {

const std::vector<ReleaseNotes>& changelog() {
    static const std::vector<ReleaseNotes> notes = {
        {"1.14.1",
         {{L"Linux: FeliDesk è anche un unico file AppImage che al primo avvio si installa nel menu e poi si "
           L"aggiorna da GitHub, con file firmati.",
           L"Linux: FeliDesk also comes as a single AppImage file that installs itself into the menu at its first "
           L"start and then updates from GitHub, with signed files."}},
         {},
         {}},
        {"1.14.0",
         {{L"Pannello dei permessi nuovo, più compatto: schede pronte (Completo, Solo guardare, Con controllo, "
           L"Personalizzato) e riquadri che si accendono e spengono con un clic.",
           L"A new, more compact permissions panel: ready-made tabs (Full, View only, With control, Custom) and "
           L"tiles switched on and off with a click."},
          {L"Una nuova richiesta di accesso parte con l'audio spento: lo accende chi vuole farlo ascoltare.",
           L"A new connection request starts with the audio off: the owner turns it on to let it be heard."},
          {L"Su Linux, con una scheda NVIDIA, il video è compresso dalla scheda e non più dal processore.",
           L"On Linux, with an NVIDIA card, the picture is compressed by the card instead of the processor."}},
         {},
         {}},
        {"1.13.0",
         {{L"Meno ritardo, anche mentre un gioco tiene occupata la scheda video: FeliDesk ha la precedenza su di essa.",
           L"Less delay, also while a game keeps the graphics card busy: FeliDesk gets precedence on it."},
          {L"Su Windows, nella qualità della sessione: l'immagine \"Subito\" sullo schermo, o \"Senza tagli\".",
           L"On Windows, in the quality of the session: the picture on the screen \"At once\", or with \"No tearing\"."},
          {L"L'accesso al file system è spento in partenza, anche per chi lo trovava acceso: si riaccende dalle "
           L"impostazioni.",
           L"File system access is off by default, also where it was found on: it is turned back on in the settings."},
          {L"La versione per Linux si controlla anche da Wayland con niri, Sway e simili.",
           L"The Linux version can also be controlled on Wayland with niri, Sway and the like."}},
         {{L"I primi secondi di una sessione sono più pronti, soprattutto sulle linee lente.",
           L"The first seconds of a session are more responsive, above all on slow lines."},
          {L"Con alcune schede video il PC controllato mandava un'immagine intera ogni secondo.",
           L"With some graphics cards the controlled computer sent a whole picture every second."},
          {L"Un pulsante del mouse di cui non arriva il rilascio non resta premuto sul PC controllato.",
           L"A mouse button whose release never arrives no longer stays held on the controlled computer."}},
         {}},
        {"1.12.2",
         {},
         {{L"Miglioramenti alla sicurezza e correzioni minori.",
           L"Security improvements and minor fixes."}},
         {}},
        {"1.12.1",
         {},
         {{L"Gli aggiornamenti si cercano nel nuovo indirizzo del progetto.",
           L"Updates are looked for at the project's new address."},
          {L"Il server di collegamento non si blocca più con connessioni che restano mute.",
           L"The connection server can no longer be blocked by connections that stay silent."},
          {L"Un PC controllato manomesso non può più far chiudere il programma di chi si collega né riempirne la "
           L"memoria.",
           L"A tampered controlled computer can no longer make the viewer's program close or fill its memory."}},
         {{L"L'accesso con GitHub: il progetto è pubblico e gli aggiornamenti non lo richiedono. L'accesso salvato "
           L"viene cancellato.",
           L"The GitHub sign-in: the project is public and updates do not need it. The saved sign-in is deleted."}}},
        {"1.12.0",
         {{L"Chi guarda conferma i fotogrammi ricevuti, e il PC controllato ne tiene in viaggio solo pochi: su una "
           L"linea lenta calano qualità e fotogrammi invece di accumularsi ritardo (serve la 1.12.0 su entrambi).",
           L"The viewer confirms the frames it receives and the controlled computer keeps only a few on their way: "
           L"on a slow line quality and frame rate drop instead of delay piling up (both need 1.12.0)."},
          {L"Puntatori più piccoli.", L"Smaller pointers."}},
         {{L"Trascinando una finestra da remoto, video e ping non salgono più a secondi di ritardo.",
           L"Dragging a window from remote no longer pushes video and ping to seconds of delay."},
          {L"Il nome sotto un puntatore compare solo quando è fermo.",
           L"The name under a pointer shows only while it rests."}},
         {}},
        {"1.11.0",
         {{L"Durante una sessione con controllo, sul PC controllato il puntatore di Windows diventa la freccia di "
           L"FeliDesk col colore di chi lo usa: arancione il proprietario, blu chi è collegato.",
           L"While somebody may control it, the controlled computer's Windows pointer becomes FeliDesk's arrow in "
           L"the colour of whoever uses it: orange the owner, blue the person connected."},
          {L"Il puntatore in uso è di colore acceso, quello fermo è sbiadito.",
           L"The pointer in use is bright, a resting one is faded."}},
         {{L"La barra ridotta di chi si collega non si apre più dopo averla trascinata.",
           L"The viewer's folded toolbar no longer opens after being dragged."},
          {L"Il puntatore in pausa resta del suo colore, sbiadito, invece di diventare grigio.",
           L"A paused pointer keeps its colour, faded, instead of turning grey."}},
         {}},
        {"1.10.0",
         {{L"Il riquadro sul PC controllato e la barra di chi si collega si trascinano e si agganciano ai bordi.",
           L"The panel on the controlled computer and the viewer's toolbar can be dragged and snap to the edges."},
          {L"Sei puntini indicano dove afferrarli.", L"Six dots show where to hold them."},
          {L"Chi è collegato può spostare il riquadro del PC controllato.",
           L"The person connected can move the controlled computer's panel."},
          {L"Sul PC controllato si vede dove punta chi è collegato, con il suo nome.",
           L"The controlled computer shows where the person connected points, with their name."},
          {L"Il riquadro ridotto mostra la durata della sessione.", L"The reduced panel shows how long the session lasts."}},
         {{L"Spazi uguali nel riquadro ridotto.", L"Even spacing in the reduced panel."},
          {L"I puntatori portano il nome del computer invece di \"Proprietario\".",
           L"Pointers carry the computer's name instead of \"Owner\"."}},
         {}},
        {"1.9.0",
         {{L"Mentre il proprietario usa il mouse, chi è collegato aspetta che resti fermo per due secondi.",
           L"While the owner uses the mouse, the person connected waits until it rests for two seconds."},
          {L"Chi si collega vede due cursori distinti: il proprio blu e quello del proprietario arancione.",
           L"Whoever connects sees two pointers: their own in blue and the owner's in orange."},
          {L"Il riquadro sul PC controllato si può ridurre a una piccola pillola.",
           L"The panel on the controlled computer can be reduced to a small pill."}},
         {{L"Il riquadro sul PC controllato è rotondo, resta sempre dentro lo schermo e si sposta su un altro "
           L"schermo trascinandolo.",
           L"The panel on the controlled computer is round, always stays on screen and can be dragged to "
           L"another screen."}},
         {}},
        {"1.8.0",
         {{L"Dopo ogni aggiornamento, questo riquadro con le novità (si riapre da Informazioni).",
           L"After each update, this panel with what changed (open it again from About)."},
          {L"All'avvio, se c'è una versione nuova, FeliDesk chiede se aggiornare.",
           L"At start-up, if there is a newer version, FeliDesk asks whether to update."},
          {L"Logo con i colori Tramonto, dal pesca al blu.", L"Logo in sunset colours, from peach to blue."}},
         {{L"Dopo un aggiornamento le icone sul desktop, nella barra delle applicazioni e degli eseguibili "
           L"vengono rinfrescate.",
           L"After an update the icons on the desktop, in the taskbar and of the programs are refreshed."}},
         {}},
        {"1.7.0",
         {{L"Volume generale e mixer delle applicazioni del PC remoto, solo per chi si connette.",
           L"Main volume and a mixer of the remote applications, for the person connecting only."},
          {L"Le scelte del volume vengono ricordate per ogni computer.", L"Volume choices are kept per computer."},
          {L"Nuovo logo.", L"New logo."}},
         {},
         {{L"Il pulsante del volume non spegne più l'audio con un solo clic: si usa il riquadro.",
           L"The volume button no longer mutes with one click: use the panel."}}},
        {"1.6.0",
         {},
         {{L"Un messaggio costruito apposta non può più chiudere FeliDesk o il server.",
           L"A crafted message can no longer close FeliDesk or the server."},
          {L"Le librerie messe nella cartella del programma vengono ignorate.",
           L"Libraries placed in the program's folder are ignored."}},
         {}},
        {"1.5.0",
         {{L"Aggiornamenti dal programma, con accesso GitHub e setup firmato.",
           L"Updates from within the program, with GitHub sign-in and a signed setup."}},
         {},
         {}},
        {"1.4.0",
         {{L"Una cartella dedicata a ogni sessione, con un riquadro per aprirla.",
           L"A folder for each session, with a banner that opens it."},
          {L"Cartella condivisa predefinita: non serve configurarla.", L"A default shared folder: nothing to set up."}},
         {{L"I file delle cartelle sincronizzate con il cloud sono di nuovo visibili.",
           L"Files in cloud synchronised folders are visible again."}},
         {}},
        {"1.3.1",
         {{L"Pulsante File con le schede Trasferimenti, PC remoto e Cartella condivisa.",
           L"A Files button with Transfers, Remote PC and Shared folder tabs."}},
         {},
         {}},
        {"1.3.0",
         {{L"Tastiera automatica tra computer con layout diversi.",
           L"Automatic keyboard between computers with different layouts."}},
         {},
         {}},
        {"1.2.0",
         {{L"Permesso Cartella condivisa; \"Trasferire file\" diventa \"Accesso al File System\".",
           L"Shared folder permission; \"Transfer files\" becomes \"File system access\"."},
          {L"File e immagini nella chat.", L"Files and pictures in the chat."}},
         {},
         {}},
        {"1.1.0",
         {{L"Fino a 120 e 144 immagini al secondo, con meno ritardo.", L"Up to 120 and 144 frames per second, with less delay."},
          {L"FeliDesk utilizzabile da remoto, con sicurezza e permessi riservati al proprietario.",
           L"FeliDesk can be used remotely; security and permissions stay with the owner."}},
         {{L"Sfondo senza bande di colore.", L"A background without colour bands."}},
         {}},
        {"1.0.0",
         {{L"Prima versione: schermo, controllo, audio, file, chat e appunti cifrati tra i due computer.",
           L"First version: screen, control, audio, files, chat and clipboard, encrypted between the two computers."}},
         {},
         {}},
    };
    return notes;
}

std::vector<const ReleaseNotes*> notesSince(const std::string& seen, const std::string& current) {
    std::vector<const ReleaseNotes*> out;
    for (const ReleaseNotes& n : changelog()) {
        const auto upTo = update::compareVersions(n.version, current);
        const auto after = update::compareVersions(n.version, seen);
        if (upTo && *upTo <= 0 && (!after || *after > 0)) out.push_back(&n);
    }
    return out;
}

}  // namespace fd::ui
