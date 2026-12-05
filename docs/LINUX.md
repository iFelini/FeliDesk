# FeliDesk per Linux – stato del porting

Branch `linux`, partito dalla 1.12.2. Il programma ha la stessa finestra della versione per Windows
(disegnata con Cairo su finestre Xlib), fa sessioni complete e si parla con la versione per Windows nei due
versi. Provato su Ubuntu 26.04 (WSL2, schermi virtuali Xvfb) e, per il server e le firme, su CachyOS.
Questo documento dice cosa è fatto, cosa è provato e cosa manca.

## Compilare su Linux
```sh
git clone -b linux https://github.com/maxim-cognigni/FeliDesk.git && cd FeliDesk
sh scripts/fetch-deps.sh                # librerie esterne a versioni fissate (git, curl, tar, bzip2)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
sh scripts/test-linux.sh build/bin      # tutte le prove (serve Xvfb; PulseAudio per quella dell'audio)
sh scripts/package-linux.sh             # cartella e archivio in dist/
```
Pacchetti di sviluppo: X11 (x11 xext xtst xfixes xrandr xi), libpulse-simple, cairo, freetype2, openh264.
Senza cairo il programma si compila solo per il terminale.

## Compilare (da Windows, senza Linux)
```powershell
.\scripts\build-linux.ps1 -Zig C:\percorso\zig.exe -Target FeliDeskServer
```
Il risultato è in `build\linux\bin`: un programma ELF x86-64 (PIE, glibc 2.31 o più recente). Zig è solo il
compilatore: per eseguirlo serve un Linux (macchina, WSL, sessione cloud).

## Fatto e compilato
| Parte | Lavoro |
|---|---|
| Dipendenze (Mbed TLS, libdatachannel, libjuice, Opus) | Compilano per Linux senza modifiche |
| `core/util`, `core/log`, `core/executor` | Divisi per sistema: percorsi, file, UTF-8, orologio, nome del computer |
| Crittografia (`crypto_mbed.cpp`) | Hash, HMAC, PBKDF2, chiavi ECDSA P-256, firme e J-PAKE tutti su Mbed TLS. Chiave pubblica `X‖Y` e firma `r‖s` identiche a Windows: i due sistemi si capiscono |
| Segreti su disco | `sealSecret`/`unsealSecret`: AES-256-GCM con una chiave casuale in `~/.local/share/FeliDesk/seal.key` (0600). Protegge da una copia delle sole impostazioni (backup, cartella copiata), **non** da chi legge i file dell'utente: è meno di DPAPI. Da sostituire con il portachiavi (libsecret) |
| Rete del server | Indirizzi del computer con `getifaddrs` al posto di `GetAdaptersAddresses` |
| `FeliDeskServer` | Arrivo con `main`, arresto con SIGINT/SIGTERM |
| Configurazione (`core/config`) | Cartelle Download e Documenti dell'utente da `~/.config/user-dirs.dirs` |
| Rete peer-to-peer (`net/peer`) | Compila su Linux senza modifiche |
| File (`core/fileio`, `files/share`, `files/transfer`) | Un'unica interfaccia per aprire, scrivere, spostare ed elencare i file, con una versione per Windows (identica a prima) e una per Linux. Su Linux: `O_NOFOLLOW` sui file ricevuti, spostamento senza sovrascrivere (`renameat2`), controllo che un file aperto stia davvero dentro la cartella condivisa tramite `/proc/self/fd`, cartelle di sistema e `~/.ssh`, `~/.config` ecc. non condivisibili. Niente "marchio di Internet" (è una funzione di Windows) |

## Provato (1-2 dicembre 2026: CachyOS con glibc 2.44, e Ubuntu 26.04 su WSL2 con gcc 15, x86-64)
- `FeliDeskServer` parte, ascolta, scrive il file della chiave con permessi 0600 e si chiude con SIGTERM
  (codice 0) senza lasciare porte aperte.
- **Windows e Linux si capiscono**: `felidesk_linkcheck` (client Windows con il codice vero, tunnel SSH,
  server Linux) ha dato 8 controlli su 8: due dispositivi si registrano (firme ECDSA fatte da CNG e
  verificate da Mbed TLS, ID da PBKDF2 identici), un messaggio firmato arriva dall'uno all'altro,
  un ID sconosciuto è segnalato, una chiave sbagliata è rifiutata. Stesso esito contro il server Windows.
- Provato solo su **127.0.0.1**: non da due reti diverse, e senza relè (`--no-relay`).
- **Compilazione nativa** sullo stesso computer (gcc 16, cmake 4.5, libstdc++): il server e le prove si
  compilano senza errori. Ha trovato un difetto che Zig non vedeva: `crypto.cpp` usava `memcpy` senza
  includere `<cstring>`.
- **`felidesk_selftest`** (testo, percorsi, file, cartella condivisa, crittografia, segreti su disco,
  configurazione): 351 controlli su Linux e 332 su Windows (gli altri sono solo di Linux), 0 errori.
  Comprende: vettori noti di SHA-256, HMAC e PBKDF2; firme false rifiutate; file d'identità danneggiato
  che dà errore senza essere sostituito; `seal.key` con permessi 0600; file ricevuti che non seguono un
  collegamento; un collegamento nella cartella condivisa che esce fuori non vale come «dentro»; cartelle di
  sistema non condivisibili.
- **Firme tra i due sistemi, nei due versi**: la firma fatta da Windows (CNG) è accettata da Linux (Mbed TLS)
  e quella fatta da Linux è accettata da Windows, e l'ID di 9 cifre calcolato dai due sistemi è lo stesso.

- **Video H.264 in software con OpenH264** (`video/openh264_codec`, `video/cpu_image`) e conversioni di
  colore BT.709 (stesso intervallo limitato del processore video di Windows), provati con
  `felidesk_videocheck`, 207 controlli, 0 errori: scena a 1280×720 e 90 fotogrammi, PSNR 45,8 dB di media
  (43,9 nel peggiore), 0,4 kB a fotogramma su una scena da desktop, codifica 5,9 ms e decodifica 4,6 ms per
  fotogramma su CachyOS (16 core, un solo thread); il primo fotogramma è un fotogramma chiave con i
  parametri (SPS e PPS), uno richiesto in mezzo ne porta di nuovi; il decoder non si blocca con dati
  rovinati (300 prove) e riparte con un fotogramma chiave dopo una perdita.
  Limite visto: a 0,5 Mbit/s e con immagine tutta rumore OpenH264 salta tutti i fotogrammi (0 kB in 30):
  il controllo di velocità di FeliDesk dovrà tenere il bitrate sopra una soglia minima.

- **X11: cattura dello schermo, puntatore e comandi** (`x11/x11_display`, `input/keymap`), provati con
  `felidesk_x11check` contro un server X vero (Xvfb 1280×720, cinque esecuzioni, 62 controlli ciascuna, 0 errori):
  - Cattura con memoria condivisa (XShm) in 1,4–1,7 ms per immagine a 1280×720; i colori sono quelli esatti
    di una finestra rossa, la sua posizione e il suo spostamento si vedono pixel per pixel.
  - Puntatore: forma con trasparenza (XFixes), posizione, punto caldo.
  - Mouse (XTest): spostamento, i cinque pulsanti del protocollo, rotella verticale e orizzontale,
    pulsante tenuto premuto rilasciato da `releaseAll`.
  - Tastiera: tasti per codice (`KEY_A`, Maiusc, frecce, Invio), tasto tenuto rilasciato da `releaseAll`,
    codici fuori dalla tastiera ignorati.
  - Caratteri digitati qualunque sia il layout (è, 日, emoji): si presta un tasto libero della tastiera,
    fino a 8 tasti, riusandoli; la mappa si restituisce uguale a prima con `releaseAll`. Ripristinare la
    mappa subito dopo ogni carattere dava una corsa con i programmi (leggevano la mappa dopo il ripristino
    e vedevano il tasto vuoto): la prova l'ha mostrata e il metodo è cambiato.
  - Tabella dei tasti tra codici di scansione di Windows e codici evdev (Num Lock e Pausa come Windows):
    controlli comuni a Windows e Linux (364 su Linux, 345 su Windows).

- **Video da un capo all'altro** (`video/host_pipeline_x11`, `video/receiver` + `receiver_cpu`), provato con
  `felidesk_pipelinecheck`, 20 controlli, 0 errori, su Xvfb 1280×720: la pipeline dell'host cattura lo
  schermo, ridimensiona se serve, codifica con OpenH264 e passa i fotogrammi spezzati in pacchetti come fa
  una sessione; il ricevitore li rimette insieme e li decodifica.
  - 30 fotogrammi al secondo, codifica 8,6 ms e decodifica 5,7 ms per fotogramma, ritardo dalla cattura
    all'immagine 14,6 ms (in un solo processo).
  - L'immagine che arriva ha il verde, il rosso e il blu dello schermo (a meno di 14 su 255) e li segue
    quando cambiano.
  - Un pacchetto perso: il ricevitore chiede un fotogramma chiave, la pipeline lo manda e l'immagine torna.
  - A richiesta l'immagine passa a 360 di altezza; uno schermo fermo costa 0 kbit/s.
  - La parte comune del ricevitore (rimessa in ordine dei pacchetti, perdite) è la stessa di Windows;
    sono separati solo la decodifica e l'uscita (`receiver_win.cpp`, `receiver_cpu.cpp`).

- **Sessioni complete** (`felidesk_sessioncheck`, 103 controlli, 0 errori, tre esecuzioni su Xvfb): due motori,
  server di collegamento, ID sconosciuto, ID non valido, collegamento a se stessi, richiesta rifiutata
  (nulla viene trasmesso prima), solo vista, permessi cambiati durante la sessione, sessione interrotta
  dal proprietario, codice sbagliato, video 1280×720 a 60 fotogrammi al secondo con ritardo 17-20 ms,
  immagine e colori dello schermo, chat nei due versi (anche con àèìòù e 日本), comandi (mouse, pulsanti,
  rotella, tasti per codice, per significato e come testo, anche fuori dal piano base, tasti lasciati
  premuti rilasciati a fine sessione), cartella condivisa con un collegamento che esce fuori che non conta
  come «dentro», immagini in chat accettate subito e altri file solo dopo il consenso.
- **Il programma `felidesk`** (`src/app/main_linux.cpp`): senza comandi apre la finestra del programma
  (`src/ui/*_x11.cpp`, `gfx_cairo.cpp`, `app_linux.cpp`; i pannelli, i widget e le schermate sono gli stessi
  file di Windows); con un comando (`host`, `view ID`, `server`, `config`) lavora da terminale. Una sola
  istanza per cartella dei dati: un secondo avvio chiede alla prima di mostrare la finestra (socket nella
  cartella dei dati). Senza area di notifica: «chiudi» lascia il programma in background.
- **Guardia del controllo remoto su X11** (`input/remote_guard_x11`, `x11/input_watch`): XInput 2 distingue i
  dispositivi veri da quelli di XTest. Scritta ma **poco provata**: in Xvfb non ci sono dispositivi veri.
- **Appunti X11** (`input/clipboard_x11`): `felidesk_clipboardcheck`, 5 controlli, contro un secondo client X:
  il testo mandato dall'altro computer si incolla (anche 300 kB con il trasferimento a pezzi, INCR), una
  immagine PNG si incolla, il testo copiato in un altro programma arriva al nostro.
- **Audio PulseAudio** (`audio/audio_pulse`, ciclo asincrono): `felidesk_audiocheck`, 3 controlli, con un
  server PulseAudio avviato dalla prova con due uscite virtuali: un tono sull'uscita viene catturato e inviato
  a pacchetti, il silenzio non viene inviato, i pacchetti si riproducono sull'altra uscita.
- **La finestra** (`scripts/try-gui.sh`, 22 controlli (24 con un server audio)): due programmi su due schermi virtuali, una «mano»
  (`felidesk_guicheck`: XTest, schermate PNG, conteggio dei colori) clicca e scrive come una persona: le
  finestre si disegnano (migliaia di colori), si scrive l'ID e si preme Collega, sull'altro schermo compare
  la richiesta, Accetta, si apre la finestra di sessione con l'altro schermo (colore a meno di 12 su 255),
  un click e un tasto arrivano, la chat del visualizzatore compare nell'isola del computer controllato (si
  contano i pixel della nuvoletta), Disconnetti chiude la sessione e l'isola sparisce.
- **Tra Windows e Linux** (`felidesk_peercheck`, 2 dicembre 2026): `peercheck` con il motore di Windows
  come visualizzatore contro un host Linux (richiesta accettata, 35 immagini H.264 di OpenH264 decodificate da
  Media Foundation, 0 perse, chat, fine sessione) e come host contro un visualizzatore Linux (la finestra del
  visualizzatore Linux mostrava un'immagine con oltre 100000 colori: lo schermo di Windows codificato dal
  codificatore hardware, decodificato da OpenH264). Con `--control` il motore di Windows ha anche comandato
  l'host Linux (schermo virtuale): puntatore a 320,180 su 320,180 attesi, pulsante 1 e tasto «a» arrivati.
  Il verso opposto (Linux che comanda Windows) non è provato: avrebbe mosso il mouse del PC in uso.
- **XWayland** (quello di WSLg): `x11::underWayland()` lo riconosce (estensione `XWAYLAND`, o uscite RandR
  con quel nome) e risponde di no su un server X normale; `felidesk view` lanciato lì si è collegato a un host
  e ne ha mostrato lo schermo (2 010 240 pixel su 2 073 600 del colore dello schermo condiviso). La finestra
  principale e `felidesk host` avvisano che farsi controllare richiede una sessione X11.

## Aggiunto il 2 dicembre 2026 (seconda parte)
- **Finestra di sessione completa**: il disegno (barra, scelte, pannelli, puntatori, statistiche, avvisi) è
  ora in `ui/session_views.cpp`, comune a Windows e Linux; ogni sistema tiene finestra, immagine, mouse e
  tastiera. Su Linux il puntatore remoto diventa un cursore X fatto dall'immagine (XRender).
- Correzione di una prova sbagliata: `try-gui.sh` credeva di vedere la chat del visualizzatore quando in
  realtà i tasti, per un campo senza focus, finivano sul computer controllato. Ora controlla che la riga
  compaia di là come ricevuta e che di là non si scriva nulla di suo.
- **Mixer audio** (`audio/apps_linux.cpp`, `audio/mix.cpp` comune): ogni flusso («sink input») è registrato
  dal monitor della sua uscita limitato a quel flusso (`pa_stream_set_monitor_stream`). `felidesk_audiocheck`
  con due programmi `pacat` a 440 e 1000 Hz: senza mix 0,289 e 0,288; zittito il secondo 0,290 e 0,000; il
  primo a metà 0,146 e 0,283. Anche dalla finestra (`try-gui.sh` con `FD_SINKS`): zittito dal mixer il
  programma a 1000 Hz, all'altro capo arrivano 297 e 0 millesimi. Provato con PulseAudio, non con PipeWire.
- **Puntatori con il nome** (`ui/host_windows_x11.cpp`): finestre fuori dal gestore, ritagliate con Shape,
  che lasciano passare il mouse. Compaiono anche nell'immagine trasmessa. La posizione lasciata dal
  proprietario dipende da XInput 2 (mouse veri): negli schermi virtuali non si può provare.
- **Icona vicino all'orologio** (`ui/tray_linux.cpp`, GDBus): StatusNotifierItem e menu
  com.canonical.dbusmenu. `felidesk_traycheck`, 8 controlli, con un pannello finto su un bus di sessione
  privato. Mai vista in KDE, XFCE o GNOME veri. Niente vassoio XEmbed (i3bar e simili).

- **Trascinamento dei file** (`ui/window_x11.cpp`, XDND versione 5): sulla finestra di sessione e sull'isola,
  con le regole di Windows (chi controlla non spedisce a sé stesso file senza il permesso). Si accettano solo
  indirizzi `file://` di questo computer. `try-gui.sh` con `guicheck drop`: un'immagine sulla chat nei due
  versi, un file con spazi e accenti e una cartella dal visualizzatore, indirizzi di altri computer rifiutati.
  Non provato con Nautilus, Dolphin o Thunar veri; liste più lunghe di 1 MB o inviate a pezzi non si accettano.

## Wayland (niri, Sway, Hyprland), 2 dicembre 2026
- `wayland/wayland_display.cpp` dà la stessa interfaccia di `x11::Display`: cattura con wlr-screencopy (memoria
  condivisa, puntatore nell'immagine), mouse con wlr-virtual-pointer (uno per uscita), tastiera con
  virtual-keyboard e la mappa della sessione; per un carattere che la tastiera non ha, per un istante una
  mappa con quel solo tasto. Si usa quando c'è `WAYLAND_DISPLAY` e il server X è XWayland (o con
  `FELIDESK_BACKEND=wayland`). Le descrizioni dei protocolli sono in `protocols/` (licenza MIT).
- `scripts/try-wayland.sh`, 6 controlli, su Sway senza monitor con un terminale `foot` che registra quello che
  riceve: colore dello schermo, clic a colonna 54 riga 14 (attese 53 e 13), tasti «a€a», cattura «Wayland».
- Allora non provato su niri e Hyprland veri, con più uscite, uscite ruotate o scalate (per niri e le
  uscite ruotate vedi più sotto).
- Sicurezza: su Wayland non si distinguono i dispositivi; durante il controllo remoto è «remoto» ciò che
  accade entro 600 ms da un'iniezione. `felidesk stop` interrompe la sessione.
- **Chiusura all'avvio sui desktop veri** (segnalata da un utente su niri, riprodotta con `guicheck wm`): il
  focus era chiesto a una finestra non ancora mostrata (BadMatch) e il gestore d'errori di Xlib chiudeva il
  programma. Corretto; `try-gui.sh` gira anche con un gestore di finestre di prova (`FD_WM=1`).
- La scorciatoia `Ctrl+Alt+F12` mostrata sull'isola non esisteva su Linux; ora c'è `Ctrl+Alt+Fine` (X11).

## Latenza, mouse, isola, tastiera e angoli (4 dicembre 2026)

### Dove nasce il ritardo, e come si legge
Nel registro di chi guarda, ogni 5 secondi con l'immagine in movimento:
`delay (ms): capture to arrived … waiting … decoding … colours … drawing … capture to screen … ;
host capture … colours … encoding …`, e all'inizio `video: first picture N ms after the session started`.
Le stesse voci sono nel riquadro delle statistiche (solo su Linux): rete (metà del ping), cattura, colori e
codifica sull'altro computer, «da là a qui», attesa, colori, disegno, totale a schermo. Nel registro del
computer controllato: `sending WxH: capture … colours … encoding …`. «Capture to arrived» comprende lavoro
dell'host e rete; i due orologi si allineano con i ping, quindi su una rete asimmetrica il totale ha
l'errore della metà della differenza tra andata e ritorno.

Cause trovate e corrette:
- il disegno usava il filtro di Cairo più lento tenendo bloccato il fotogramma, ogni fotogramma in coda era
  convertito in colori e confermato appena arrivato: l'host continuava a spedire e la coda cresceva;
- mentre il primo fotogramma chiave (centinaia di kB) era ancora in arrivo, chi guarda ne chiedeva altri;
- le impostazioni rimandate dopo l'accettazione facevano ripartire il video con un secondo fotogramma chiave;
- un pacchetto video scadeva dopo 400 ms: su una linea lenta il primo fotogramma chiave era abbandonato a
  metà (su Linux ora 3 s);
- il controllo di velocità scambiava il tempo di trasmissione di un fotogramma grande per un blocco.

Le richieste di fotogrammi chiave, il secondo fotogramma chiave all'avvio e il controllo di velocità sono
corretti anche nel codice per Windows (la scadenza dei pacchetti lì resta di 400 ms: sulle linee simulate
allungarla non portava benefici). Lì si è aggiunta un'altra causa: i
codificatori (NVIDIA e quello software di Microsoft) ricevevano troppo tardi la distanza tra i fotogrammi
chiave e ne producevano uno ogni 60 immagini. Prove: `felidesk_tests --filter key-spacing` e
`--net --filter first-picture`.

Misure in WSL2 a 1920×1080 con lo schermo che scorre, stessi programmi prima e dopo: dalla cattura allo
schermo 18–19 ms (prima 22–23 ms alla sola decodifica, senza il disegno), 60 fotogrammi mostrati al
secondo (prima 52–53 decodificati), processore di chi guarda 46% (prima 69%), prima immagine 110 ms dopo
l'inizio della sessione. Con linea simulata (`netsim`): a 3 Mbit/s e 30 ms la prima immagine arriva dopo
circa 1,4 s e il ritardo scende a circa 40 ms in 2 s (prima 1,1–2,3 s per oltre 8 s); a 1,5 Mbit/s e 40 ms
prima immagine dopo circa 2,5 s e poi 57 ms a schermo fermo (prima mai sotto 2 s); con 2% di perdite la
prima immagine passa da circa 4,7 s a 1,2 s.

Limiti rimasti: con una linea sotto i 2 Mbit/s e cambi di scena continui OpenH264 inserisce fotogrammi
chiave non richiesti e il ritardo torna a centinaia di millisecondi; con perdite il trasporto (SCTP)
rallenta; il codificatore usa un solo thread.

### Mouse
Cause dei comandi che «smettevano di funzionare», riprodotte con `scripts/try-mouse.sh` (7 controlli
falliti con il programma di prima, 0 su 12 ora): un rilascio perso su un pulsante della barra faceva
ingoiare il rilascio successivo, lasciando il pulsante premuto sull'altro computer (da lì in poi i
movimenti erano un trascinamento); un rilascio perso sull'immagine o un Maiusc perso restavano premuti; due
movimenti ravvicinati perdevano il secondo. In più: su Wayland un tasto ripetuto restava premuto, la
connessione al compositore o al server X persa non veniva rifatta, e il computer controllato ora rilascia
da sé un pulsante di cui non è arrivato il rilascio. Il movimento del mouse vero del proprietario non è più
dedotto da movimenti iniettati.

### Isola e finestre
Le finestre non ridimensionabili dichiarano la stessa misura minima e massima: è il modo in cui niri (e gli
altri compositori a piastrelle) riconoscono una finestra da lasciare flottante. Prima la minima era quella
dell'isola ridotta e la massima quella estesa, e niri la affiancava alle altre.

Angoli: l'isola era dipinta su uno sfondo pieno e ritagliata solo con l'estensione Shape, che
xwayland-satellite ignora. Con un compositore le finestre arrotondate usano ora un visuale a 32 bit con
trasparenza e bordo sfumato; senza compositore resta il ritaglio con Shape.

### Tastiere diverse
«Automatica» (partenza): se i due computer dichiarano lo stesso layout i tasti viaggiano per posizione;
altrimenti viaggia quello che il tasto scrive sulla tastiera di chi guarda, e l'host lo scrive con il tasto
che nel suo layout produce quel carattere (con Maiusc o AltGr se serve), prestando un tasto libero solo
per i caratteri che non ha. Le scorciatoie (Ctrl, Alt, Super) viaggiano per significato: Ctrl+Z resta
Ctrl+Z tra AZERTY e QWERTY. «Tasti fisici» manda sempre le posizioni. La scelta è nel pulsante tastiera
della barra. Un host Wayland con più layout attivi non può dire quale è in uso: in quel caso si mandano i
caratteri. `felidesk view` da terminale segue le stesse regole di «Automatica».

### Prove aggiunte
`try-mouse.sh`, `try-keyboard.sh` (due schermi virtuali con layout francese e americano nelle combinazioni
possibili), `try-gui.sh` anche con `FD_COMPOSITED=1` (angoli trasparenti, isola ridotta ed estesa,
finestre flottanti secondo la regola di niri), una prova con tastiera francese in `try-wayland.sh`.

### Niri vero (niri 26.04 e xwayland-satellite 0.8.3, Arch in WSL2)
niri in finestra dentro un Sway senza monitor. Provato: richiesta di collegamento flottante 500×620,
accettazione, isola flottante 680×64, ridotta 164×40 e con la chat 680×540, Disconnetti, tre
collegamenti di seguito; immagine dritta; clic nel punto giusto, anche 25 di fila; visualizzatore (finestra
e da terminale) su niri con tastiera francese verso un computer americano: lettere, virgola, Ctrl+A,
€, @ ed é arrivano giusti. Difetti trovati così e corretti:
- un'uscita ruotata o specchiata si vedeva coricata (la cattura dà il pannello com'è montato): ora è
  rimessa dritta e il mouse riceve le coordinate del pannello (`try-wayland.sh` prova le otto
  rotazioni su Sway);
- il segno di euro era scritto sul tasto «euro» della mappa, oltre il codice 255, che i programmi
  di XWayland non ricevono;
- `felidesk view` mandava solo le posizioni dei tasti;
- chi guardava vedeva un puntatore «del proprietario» in un punto senza senso.

niri centra le finestre flottanti e disegna il suo anello di selezione come rettangolo pieno dietro
agli angoli trasparenti; un'applicazione X11 non può cambiare né l'uno né l'altro. La regola per
`config.kdl` (isola in alto, angoli puliti), provata, è in `LEGGIMI-LINUX.txt`.

### Codifica con la scheda NVIDIA (NVENC)
`video/nvenc_codec.cpp`: le librerie del driver si caricano mentre il programma gira (servono solo le intestazioni
`ffnvcodec` per compilare); senza scheda, o se fallisce, si torna a OpenH264. Cattura e conversione dei colori
restano sul processore. Misure in WSL2 con RTX 4070 SUPER: 1920x1080 in movimento 3,3 ms contro 5,4 ms di
OpenH264; con immagini difficili la scheda resta sui 2-4 ms a 1080p mentre OpenH264 sale fino a decine di ms
e salta fotogrammi (la scheda li manda tutti, con meno qualita'). A 2560x1440 in WSL i tempi oscillano (7-11 ms,
OpenH264 8-10 ms). AMD e Intel (VA-API) non sono fatti: in WSL il driver VA-API non si avvia.

### AppImage e aggiornamenti
`scripts/package-appimage.sh` mette il programma in un AppImage (runtime `type2-runtime` 20251108, controllato
con la sua impronta; le librerie restano quelle del sistema). `scripts/appimage/AppRun` al primo avvio lo
installa per l'utente. `update/updater_linux.cpp` legge le release `linux-X.Y.Z` e scarica con `curl`; il file
prende il posto di quello in uso solo con la firma giusta, creata con `felidesk_sign sign-appimage CHIAVE FILE
VERSIONE` (il messaggio firmato e' diverso da quello di Windows). Provati con una chiave di prova e un `curl`
finto: installazione al primo avvio, ricerca, "Aggiorna", sostituzione e riavvio (Xvfb).

## Non provato
- Il relè (STUN/TURN) su Linux e il collegamento tra due PC attraverso il server da Internet.
- Le prove complete di Windows (`felidesk_tests`) non sono portate: su Linux girano le prove di
  `scripts/test-linux.sh` (selftest, videocheck, x11check, pipelinecheck, sessioncheck, clipboardcheck,
  audiocheck, traycheck, try-linux, try-gui, try-mouse, try-keyboard, try-wayland).
- Un monitor vero (le prove sono su Xvfb e su compositori senza monitor); GNOME e KDE in particolare (le finestre senza
  gestore di finestre si comportano come con un gestore minimo: titolo, bottoni e ridimensionamento sono
  disegnati dal programma).
- Il comando di un host Windows da un visualizzatore Linux.
- Hyprland; niri su un PC vero, con scheda video, più monitor o scala diversa da 1.
- Su Linux le porte di connessione cominciano da 32768, non da 49152: la regola del relè sulle porte del
  computer stesso va rivista.

## Da fare per il programma completo
- Farsi controllare su GNOME e KDE in Wayland: portale ScreenCast + PipeWire per la cattura, portale
  RemoteDesktop (con libei) per i comandi; il desktop chiede il consenso all'utente.
- Codifica H.264 con le schede AMD e Intel (VA-API); con NVIDIA si usa gia' la scheda (NVENC).
- Pacchetti .deb e di altre distribuzioni; il binario attuale richiede glibc 2.43.
- Segreti nel portachiavi (libsecret) al posto del file `seal.key`.
- Vassoio XEmbed per i desktop senza StatusNotifierItem.
- Provare su GNOME, KDE e con più monitor veri.
