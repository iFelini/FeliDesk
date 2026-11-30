# FeliDesk 1.12.1 – rapporto dei test

Data: 30 novembre 2026, un solo computer.

## Novità
- Aggiornamenti dal nuovo indirizzo `maxim-cognigni/FeliDesk`, senza accesso con GitHub; l'accesso
  salvato dalle versioni precedenti viene cancellato.
- Corretti tre difetti trovati da un'analisi di sicurezza: numero di monitor fuori elenco, memoria
  occupata da video mai completato, server bloccato da connessioni mute.

## Esito: 41 voci, 1156 controlli, 0 errori, viste comprese
`hostile-input` ora comprende i tre casi: **senza le correzioni falliscono 8 controlli**, con le
correzioni passano tutti. `updates` controlla che nessuna richiesta porti un accesso, i limiti di
GitHub, i setup alterati o firmati diversamente, e comprende una richiesta vera e anonima. Eseguiti
con `--quiet`, con un gioco aperto sullo schermo. Saltati quelli che muovono il mouse o cambiano il
puntatore, il suono, le linee simulate e le prestazioni.

**Non verificati:** un aggiornamento vero col tasto Aggiorna dal nuovo indirizzo (possibile solo dalla
versione successiva), il server corretto
raggiunto da Internet, la 1.12.1 tra due PC.

---

# Rapporto della versione 1.12.0

Data: 30 novembre 2026, un solo computer. **La 1.12.0 non è ancora stata provata tra due PC.**

## Novità
- Il video si regola sulle conferme di chi guarda: poco in viaggio, bitrate secondo il ritardo.
- Puntatori più piccoli, nome visibile solo quando sono fermi.

## La causa del ritardo
Il programma rallentava solo quando la coda locale superava una soglia, ma la libreria di rete accetta
fino a 8 MB prima di mostrarne una: su una linea da 10 Mbit/s sono secondi di video già in coda, e il
ping, sulla stessa connessione, aspetta dietro.

## Misure su linee simulate (`congestion --net`)
Due connessioni vere sullo stesso PC attraverso un relè che limita velocità, ritardo e coda; il video
è fatto di byte casuali della grandezza che darebbe il codificatore, e la riga 1.11.0 usa la stessa
regola di invio di quella versione, riprodotta nel banco di prova. 10 secondi di "finestra
trascinata"; ritardo dalla cattura all'arrivo.

| Linea | Versione | Mediana | 95% | Ping 95% | fps | Mbit/s |
|---|---|---|---|---|---|---|
| 10 Mbit/s, 40 ms | 1.11.0 | 9960 ms | 11131 ms | * | 14 | 4,8 |
| | **1.12.0** | **61 ms** | **79 ms** | 87 ms | 56 | 8,9 |
| 30 Mbit/s, 24 ms | 1.11.0 | 317 ms | 554 ms | 591 ms | 41 | 20,8 |
| | **1.12.0** | **49 ms** | **69 ms** | 67 ms | 58 | 27,0 |
| 4 Mbit/s, 80 ms | 1.11.0 | 9066 ms | 12278 ms | * | 10 | 3,3 |
| | **1.12.0** | **71 ms** | **105 ms** | 132 ms | 55 | 3,6 |
| 20 Mbit/s, 60 ms, 120 fps | 1.11.0 | 296 ms | 459 ms | 1680 ms | 7 | 1,8 |
| | **1.12.0** | **63 ms** | **76 ms** | 101 ms | 114 | 18,1 |
| 10 Mbit/s, perdite 1% | 1.11.0 | 3950 ms | 8501 ms | * | 26 | 7,8 |
| | **1.12.0** | **32 ms** | **136 ms** | 535 ms | 48 | 1,5 |

\* quasi nessun ping è tornato in tempo utile: il valore misurato non è rappresentativo.

Con l'1% di pacchetti persi il video resta puntuale ma usa poca banda (immagine meno nitida): è il
limite del controllo di congestione di SCTP. Gli altri tre algoritmi disponibili, provati, non vanno
meglio. Con chi guarda **non aggiornato** e il PC controllato nuovo la mediana sta tra 34 e 233 ms, ma
il 95% arriva da 0,3 a 4 secondi. Una corsa per scenario: i numeri variano di qualche decina di
millisecondi da una all'altra.

## Esito: 41 voci, 1126 controlli, 0 errori, viste comprese
`rate-control` (decisioni del regolatore con un orologio finto), `owner-session` (una sessione vera
conferma i fotogrammi), `pointer` (freccia più piccola). Eseguiti con `--quiet`, senza la finestra
delle prove video, con un gioco aperto sullo schermo. `congestion --net` eseguita a parte: 30
controlli, 0 errori. Saltati quelli che muovono il mouse o cambiano il puntatore, il suono, lo STUN
pubblico e le prestazioni.

**Non verificati:** il miglioramento tra due PC veri, con la cattura e il codificatore reali su una
linea lenta; i puntatori più piccoli e il nome nascosto visti sullo schermo; le prestazioni durante un
trasferimento di file.

---

# Rapporto della versione 1.11.0

Data: 29 novembre 2026, un solo computer. **La 1.11.0 non è ancora stata provata tra due PC.**

## Novità
- Puntatore di Windows del PC controllato sostituito dalla freccia di FeliDesk, acceso o sbiadito.
- La barra ridotta di chi si collega non si apre più dopo un trascinamento.

## Esito: 39 voci, 1113 controlli, 0 errori, viste comprese
`pointer` (chi ha il mouse e quando è acceso, disegno della freccia, colori delle altre forme, forma
inviata a chi guarda) e `owner-views`: il nuovo controllo sul trascinamento della barra ridotta,
con il rilascio sopra la barra, fallisce con il codice della 1.10.0 e passa con quello nuovo.
Le viste sono disegnate fuori dallo schermo; le prove video mostrano invece in alto a sinistra la loro
finestra con rettangoli in movimento. Saltati quelli che muovono il mouse, il suono, lo STUN pubblico, le
prestazioni e il controllo sul ritorno del controllo dopo la pausa (mouse in uso).

**Prova del puntatore vero** (`pointer --pointer`, eseguita con il consenso dell'utente): 35 controlli,
0 errori. I puntatori di sistema cambiano e tornano identici, il file `pointer.changed` compare e
sparisce, e una modifica lasciata da un'esecuzione interrotta (simulata) viene annullata all'avvio
successivo. Un controllo separato ha trovato i 12 puntatori uguali a prima.

**Non verificati:** l'aspetto dei puntatori durante una sessione vera, sul PC controllato e visto da
chi è collegato, il ripristino dopo una vera chiusura forzata di FeliDesk, DPI diversi da 100%.

---

# Rapporto della versione 1.10.0

Data: 29 novembre 2026, un solo computer. **La 1.10.0 non è ancora stata provata tra due PC.**

## Novità
- Indicatore e barra di chi si collega trascinabili, con aggancio ai bordi e sei puntini.
- Spazi uguali e durata della sessione nell'indicatore ridotto.
- Sul PC controllato i puntatori con i nomi; nomi dei computer al posto di "Proprietario".

## Esito: 38 voci, 1080 controlli, 0 errori, viste comprese
`owner-mouse` (regole di aggancio comprese), `owner-session` (nomi, punto indicato da chi è
collegato) e `owner-views` (barra trascinata nell'angolo e sul bordo, pillola trascinata senza
aprirsi e poi aperta; indicatore ridotto e riaperto, sei puntini al passaggio; proprietà dei
puntatori). Le viste sono rimaste fuori dallo schermo perché era aperto un gioco;
le prove video hanno però mostrato la loro finestra con rettangoli in movimento. Saltati quelli
che muovono il mouse, il suono, lo STUN pubblico, le prestazioni e gli appunti (contenevano dati
non testuali). Nell'ultimo giro sono saltati anche i due controlli sul ritorno del controllo dopo la
pausa, perché il mouse del PC era in uso: erano passati nel giro precedente, con lo stesso codice
del programma.

**Non verificati:** il trascinamento dell'indicatore con il mouse e il suo aggancio sullo schermo, il
passaggio tra due schermi, i puntatori visti sul PC controllato durante una sessione vera (e che non
compaiano nell'immagine inviata), lo spostamento dell'indicatore da parte di chi è collegato.

---

# Rapporto della versione 1.9.0

Data: 29 novembre 2026, un solo computer.

## Novità
- Il mouse del proprietario ha la precedenza fino a due secondi dopo che si è fermato.
- Chi si collega vede il proprio puntatore (blu) e quello del proprietario (arancione).
- Indicatore sul PC controllato: rotondo, riducibile, sempre dentro lo schermo.

## Esito: 33 test eseguiti, 1 controllo non riuscito per le condizioni della prova
Saltati **input-live** e **remote-window** (muovono il mouse), STUN pubblico e le prestazioni; il
suono non è stato riprodotto. Non è riuscito il controllo di `session-code-data` che aspetta la
forma del puntatore: durante la prova era in corso un gioco che lo teneva nascosto. Gli altri
controlli passano, dopo aver corretto un test (`news`) legato al numero di versione.

`owner-mouse` (quando conta il mouse del proprietario, cosa può ancora fare chi è collegato, colori,
limiti dello schermo), `owner-session` (chi si collega viene avvisato; libero di nuovo dopo circa
2 secondi) e `owner-views` (indicatore ridotto, riaperto e tenuto dentro lo schermo; disegno dei due
puntatori). L'indicatore è stato visto sullo schermo, con gli angoli trasparenti.

**Non verificati:** il mouse vero del proprietario contro quello di chi è collegato tra due PC, il
puntatore blu di chi controlla visto a schermo, lo spostamento dell'indicatore con il trascinamento e
tra due schermi (ce n'era uno solo).

---

# Rapporto della versione 1.8.0

Data: 29 novembre 2026, un solo computer.

## Novità
- Logo con i colori Tramonto.
- Riquadro delle novità dopo un aggiornamento e domanda di aggiornamento all'avvio.
- Il setup dà alle icone un file con il numero di versione, aggiorna i collegamenti (anche sul
  desktop e sulla barra) e chiede a Windows di rileggerle.

## Esito: 31 test eseguiti, 1015 controlli, 0 errori (con `--sound --views`)
Saltati **input-live** e **remote-window** (muovono il mouse), STUN pubblico e le prestazioni.
`news` verifica l'elenco delle versioni e le impostazioni; `shortcuts` che cambia l'icona solo
ai collegamenti verso FeliDesk. Con il programma impacchettato e un profilo di prova: il riquadro
delle novità compare, si chiude, resta chiuso al riavvio. La domanda di aggiornamento è stata
vista a schermo con una modifica temporanea (poi tolta) che simulava una versione disponibile.
Le icone dentro i tre eseguibili sono quelle nuove.

Trovato e corretto durante le prove: il velo nero dietro i riquadri lasciava puntini neri sullo
schermo di questo PC.

**Non verificati:** il setup 1.8.0 eseguito davvero (quindi il rinfresco delle icone sul desktop e
sulla barra), la domanda di aggiornamento con un aggiornamento vero.

---

# Rapporto della versione 1.7.0

Data: 29 novembre 2026, un solo computer.

## Novità
- Logo nuovo in icone, interfaccia, notifiche e setup; contorno più spesso nelle misure piccole.
- Volume: volume generale e mixer delle applicazioni del PC remoto, solo per chi si connette, con le
  scelte ricordate per computer.

## Esito: 29 test eseguiti, 976 controlli, 0 errori (con `--sound --views`)
Saltati **input-live** e **remote-window** (muovono il mouse), STUN pubblico e le prestazioni.

- `app-audio`: raggruppamento dei processi e cattura di un solo programma. Un tono di ampiezza 0,002
  viene catturato a 0,00200; un altro programma risulta a zero. Se il tono viene azzerato nel mixer
  di Windows, anche la cattura è a zero.
- `mixer-sound`: percorso intero fino alla decodifica Opus, con un secondo programma: valore
  efficace 0,00143 al 100%, 0,00035 al 25% (guadagno), zero se escluso, poi di nuovo 0,00143.
- `mixer-session`: scelte salvate e rilette, riapplicate alla connessione successiva, elenco
  richiesto solo a mixer aperto.
- `audio-view` e `logo-view`: riquadro del volume (cursore e muto di un'applicazione) e logo
  disegnati fuori dallo schermo e controllati a vista.

**Non verificati:** ascolto a orecchio tra due PC (qualità e ritardo con il mixer attivo, anche dopo
molti minuti), Windows 10, un PC controllato con la 1.6.0 o precedente, programmi eseguiti come
amministratore, finestra del setup e barra delle applicazioni con il logo nuovo viste a schermo.

---

# Rapporto della versione 1.6.0

Data: 29 novembre 2026, un solo computer.

## Correzioni
- Un messaggio ricevuto con migliaia di livelli di annidamento chiudeva il programma (esaurimento
  dello stack): il server con circa 20 KB da chiunque ne avesse la chiave, e una sessione approvata,
  anche di sola visione, con circa 16 KB, nei due versi.
- Le DLL messe nella cartella del programma venivano caricate all'avvio.

## Esito: 23 test eseguiti, 909 controlli, 0 errori
Saltati **input-live** e **remote-window** (muovono il mouse), **chat-view**, STUN pubblico e le
prestazioni. Il nuovo test `hostile-input` verifica il limite, il server, una sessione di sola
visione con messaggi annidati nei due versi (che poi continua a funzionare), l'opzione di
caricamento delle librerie e i controlli comuni di Windows.

Ripetute su un solo PC, in locale, le prove che con la 1.5.0 chiudevano il programma: server
separato, programma che ospita il server, canale dei file nei due versi. Nessuna chiusura. Con una
copia di `bcrypt.dll` accanto a FeliDeskServer.exe viene ora caricata quella di System32;
FeliDesk.exe e il setup hanno la stessa opzione (letta nel file, non provata con una DLL accanto).

**Non verificati:** prove casuali prolungate, attacchi da Internet, relay, due PC.

---

# Rapporto della versione 1.5.0

Data: 29 novembre 2026, un solo computer.

## Novità
- Tasto **Aggiorna**: le nuove versioni arrivano dalle release della repository privata, con accesso
  GitHub e setup firmato (vedi [AGGIORNAMENTI.md](AGGIORNAMENTI.md)).

## Esito: 22 test eseguiti, 873 controlli, 0 errori
Saltati **input-live** e **remote-window** (muovono il mouse), **chat-view**, STUN pubblico e le
prestazioni. `updates` usa un GitHub simulato: accesso con codice, rinnovo e scadenza del token,
rinvii senza autorizzazione verso altri server, rifiuto di setup alterati, firmati con un'altra
chiave o di un'altra versione. Eseguito anche con `--stun`, che aggiunge una richiesta HTTPS reale e
anonima a GitHub (46 controlli). GitHub ha accettato il Client ID per una richiesta di codice.

**Non verificati:** l'accesso con un account GitHub reale dal programma, lo scaricamento da una
release reale, l'installazione e il riavvio avviati dal tasto **Aggiorna**, la sezione
Aggiornamenti vista a schermo. Il primo aggiornamento reale sarà possibile con la versione successiva
alla 1.5.0.

---

# Rapporto della versione 1.4.0

Data: 29 novembre 2026, un solo computer.

## Novità
- Una cartella dedicata a ogni sessione; la scheda **Cartella condivisa** mostra solo quella.
- Cartella condivisa predefinita: non serve configurarla.
- Riquadro per aprire la cartella della sessione, su entrambi i PC.
- Corretto: i file di cartelle sincronizzate (cloud) non vengono più nascosti come collegamenti.

## Esito: 22 test, 843 controlli, 0 errori
Tutta la suite tranne **input-live** e **remote-window** (muovono il mouse), STUN pubblico e le
prestazioni. `share-and-chat` verifica cartelle di sessione, visibilità limitata, tentativi di uscita
e destinazione dei file; il pannello File è stato controllato disegnandolo fuori dallo schermo.

Non verificati: il clic sul riquadro (apre Esplora file), file sincronizzati da un servizio cloud
reale, la pagina Sicurezza e la finestra di richiesta viste a schermo.

---

# Rapporto della versione 1.3.1

Data: 29 novembre 2026. Modifica dell'interfaccia: il pulsante **File** apre schede separate per il
PC remoto e per la cartella condivisa, secondo i permessi. Eseguiti su questa versione: remote-policy,
remote-control-session, share-and-chat e il pannello disegnato fuori dallo schermo (166 controlli, 0
errori). Le altre prove valgono dalla 1.3.0 e non sono state ripetute.

---

# Rapporto della versione 1.3.0

Data: 29 novembre 2026, un solo computer. **La 1.3.0 non è ancora stata provata tra due PC.**

## Novità
Tastiera automatica: con layout diversi il PC controllato riceve i caratteri scritti da chi controlla.

## Esito: 24 test, 848 controlli, 0 errori

Comprendono tutte le prove precedenti, anche quelle con mouse e finestre (input-live, remote-window,
sessioni complete, appunti, chat disegnata fuori dallo schermo).

| Test | Cosa verifica |
|---|---|
| keyboard (36 controlli) | con un layout inventato: caratteri, Maiusc, AltGr non inoltrato, tasti morti, caratteri doppi (emoji), tasti speciali, scorciatoie per significato, Blocco maiuscole, modo a tasti fisici; eventi generati dal lato controllato (catturati) |
| input-live | oltre a mouse e tasti: cirillico, greco, ß, ñ, € ed emoji inviati in una sessione reale e scritti correttamente in una finestra, con layout italiano in uso |

Non verificati: la cattura da una tastiera fisica con **due layout realmente diversi** (sul PC è
disponibile un solo layout, e nessuno è stato aggiunto), i tasti morti di un layout reale, il menu
Tastiera visto a schermo, STUN pubblico, prestazioni, compatibilità con versioni precedenti.

---

# Rapporto della versione 1.2.0

Data: 29 novembre 2026, un solo computer. **La 1.2.0 non è ancora stata provata tra due PC.**

## Novità
- Permesso *Trasferire file* rinominato **Accesso al File System**.
- Nuovo permesso **Cartella condivisa** con cartella scelta dal proprietario.
- File nella chat, con anteprima delle immagini.

## Esito: 21 test, 791 controlli, 0 errori

Comprendono tutte le prove precedenti non interattive (sessioni complete, file nei due sensi, relay,
audio, appunti, percorso GDI) e:

| Test | Cosa verifica |
|---|---|
| share-and-chat (63 controlli) | cartelle non condivisibili; tentativi di uscita con `..`, percorsi assoluti e una *junction* reale, in elenco, scaricamento e caricamento; sola cartella e accesso completo; allegati senza permessi sui file, conferma per i file non immagine |
| chat-view | la chat con allegati disegnata dal pannello reale fuori dallo schermo e controllata a vista |

Non eseguiti su questa versione: **input-live** e **remote-window** (muovono il mouse), STUN pubblico,
prestazioni, la pagina Sicurezza e le finestre di richiesta con le nuove righe viste a schermo,
trascinamento di file sulla chat, finestre di scelta file e cartella, compatibilità con la 1.1.0.

---

# Rapporto della versione 1.1.0

Data: 29 novembre 2026. Prove automatiche eseguite **su un solo computer**. Il collegamento tra i due
PC dell'utente è stato confermato funzionante dall'utente con la versione 1.0.0, non ancora con la 1.1.0.

## Novità della 1.1.0

- 120 e 144 fps; ritmo di cattura rivisto; corretta un'attesa inutile nel ricevitore video.
- Movimenti del mouse su un canale separato, senza ritrasmissioni (usato solo se anche l'altro
  PC ha la 1.1.0).
- FeliDesk utilizzabile da remoto, con sicurezza, rete e autorizzazioni riservate al proprietario.
- Sfondo delle finestre senza bande di colore.
- Il blocco di spegnimento, riavvio e sospensione era stato sviluppato ed è stato **rimosso su
  richiesta**: non fa parte di questa versione.

## Esito della versione finale

19 test eseguiti, 708 controlli, 0 errori: crittografia, protocolli, configurazione, codifica video (NVENC,
AMF, software), audio, percorso GDI + software, STUN, sessioni complete (approvazione, codice,
file, chat, accesso non presidiato, ciclo del controllo remoto), relay, sfondo, regole per
l'operatore remoto.

| Controllo | Esito |
|---|---|
| Sfondo 1920 × 1080: salto massimo tra pixel vicini / tra blocchi di 16 pixel | 2 livelli / 0,92 |
| Calcolo dello sfondo 1920 × 1080 | 8,8 ms (solo quando la finestra cambia dimensione) |
| Video in sessione, 2560 × 1440 | 60,0 fps |

Non eseguiti sulla versione finale:
- **appunti**: saltato, perché conteneva dati non testuali da non sovrascrivere;
- **input-live** e **remote-window** (muovono il mouse): superati il giorno stesso su una build
  precedente alla rimozione del blocco, 18 controlli;
- **compatibilità tra 1.0.0 e 1.1.0**: prevista dal protocollo, non provata.

## Prestazioni prima e dopo (loopback, 2560 × 1440 salvo diversa indicazione)

Misurate con `felidesk_bench`: una finestra disegna un numero a ogni fotogramma del monitor (199 Hz),
chi guarda lo rilegge dall'immagine decodificata. "Tasto → immagine" va dall'invio di un tasto
all'arrivo dell'immagine che ne mostra l'effetto. Valori mediani (95° percentile), una prova da
15 secondi per riga, build con le sole modifiche alle prestazioni.

| Richiesta | Versione | Immagini distinte/s | Disegno → decodificato | Tasto → immagine | Banda |
|---|---|---|---|---|---|
| 120 fps | 1.0.0 | 60,0 | 17,1 ms (22,8) | 26,7 ms (33,9) | 13,4 Mbit/s |
| 120 fps | 1.1.0 | 119,9 | 16,8 ms (20,1) | 20,5 ms (25,9) | 21,1 Mbit/s |
| 144 fps | 1.1.0 | 143,5 | 17,1 ms (21,1) | 20,9 ms (25,4) | 25,2 Mbit/s |
| 120 fps, 1080p | 1.0.0 | 59,8 | 15,8 ms (24,6) | 23,4 ms (33,1) | 7,8 Mbit/s |
| 120 fps, 1080p | 1.1.0 | 110,8 | 15,1 ms (17,2) | 20,0 ms (24,9) | 11,8 Mbit/s |
| 144 fps, 1080p | 1.1.0 | 142,5 | 15,2 ms (18,5) | 19,6 ms (24,0) | 14,8 Mbit/s |

**A 60 fps non è emerso alcun miglioramento misurabile**: la 1.0.0 li raggiungeva già, e in prove
ripetute le due versioni variano allo stesso modo (disegno → decodificato tra 9 e 21 ms secondo la
fase tra sorgente e monitor). Il tempo dall'invio di un tasto alla sua applicazione era e resta di
circa 0,2 ms in locale. I numeri non includono la rete né la visualizzazione sul monitor di chi
guarda.

---

# Rapporto della versione 1.0.0

Data: 29 novembre 2026. Tutte le prove sono state eseguite **su un solo computer**.

## Ambiente

| | |
|---|---|
| Sistema | Windows 11 Pro 64 bit, build 26300 |
| CPU / RAM | AMD Ryzen 5 7600 (12 thread) / 31 GB |
| GPU | NVIDIA GeForce RTX 4070 SUPER (monitor 2560 × 1440), AMD Radeon integrata |
| Scala schermo | 100 % |
| Compilatore | MSVC 14.44 (Visual Studio Build Tools 2022), Release |

## Come ripetere i test

```powershell
.\build\Release\bin\felidesk_tests.exe --input --stun --perf 60
```

`--input` muove per un istante il mouse e scrive in una finestra di prova; `--stun` invia una
richiesta STUN a `stun.l.google.com`; la suite apre finestre di prova animate, usa per un momento gli
appunti (solo se contengono testo, poi li ripristina) e avvia server locali: Windows può mostrare la
richiesta del firewall.

## Suite automatica: 19 test, 646 controlli, 0 errori

| Test | Cosa verifica |
|---|---|
| crypto | firme, derivazione ID, identità DPAPI (file alterato rifiutato), HMAC con vettore RFC 4231 |
| pake | J-PAKE: stessa password → stessa chiave; password diversa → chiavi diverse |
| envelope | firme dei messaggi, replay, destinatario errato, mittente falsificato, orologio errato |
| paths-urls | percorsi pericolosi rifiutati, indirizzi server e inviti |
| config | salvataggio impostazioni, segreti cifrati nel file, revoca |
| input-mapping | coordinate su monitor principale e a sinistra |
| png | codifica e decodifica |
| video-codec | NVENC, AMD AMF e codificatore software Microsoft: codifica, fotogramma chiave forzato, decodifica |
| audio | cattura loopback → Opus → riproduzione (silenziata) |
| clipboard | scrittura e rilevazione degli appunti |
| fallback-gdi-software | cattura GDI + codifica software, fotogrammi decodificati |
| stun-public | scoperta dell'indirizzo pubblico tramite STUN reale |
| server-key | chiave del server errata rifiutata |
| session-approval | utente non in linea, rifiuto, nessun video prima del consenso, sola visualizzazione, permessi modificati in corso, interruzione dal proprietario |
| session-code-data | codice errato/corretto, 60 fps, immagine verificata e convertita, cambio qualità (720p/30), chat, cartella con file da 24 MiB nei due sensi con confronto byte per byte, percorsi di rete rifiutati, annullamento senza residui, riconnessione automatica, chiave fissata cambiata |
| session-unattended-limits | password non presidiata, dispositivo autorizzato e revoca, blocco dopo tentativi errati e nuovo codice, connessioni disattivate |
| session-relay | client TURN indipendente: credenziali errate rifiutate, allocazione e inoltro nei due sensi |
| input-live | clic e tasti attraverso una sessione reale fino a una finestra; ignorati dopo la revoca del permesso |
| performance | misure riportate sotto |

## Prestazioni (loopback sullo stesso PC)

Contenuto di prova: finestra 1920 × 1080 con rettangoli in movimento a 60 fps, 60 secondi per riga.
Host e controllo girano nello stesso processo di prova.

| Uscita | FPS medi (minimo) | Bitrate | Cattura → decodificato | Codifica | Decodifica | CPU host + controllo | Memoria privata | Persi |
|---|---|---|---|---|---|---|---|---|
| 1920 × 1080 | 59,9 (56,6) | 4,1 Mbit/s | 4,5 ms | 4,0 ms | 0,20 ms | 11,6 % di un core | 215 MiB | 0 |
| 2560 × 1440 | 59,9 (58,6) | 3,7 Mbit/s | 6,4 ms | 5,9 ms | 0,20 ms | 8,6 % di un core | 254 MiB | 0 |

La CPU include l'animazione di prova (2,6 % di un core da sola).

**Come leggere questi numeri.** La latenza non include la visualizzazione sul monitor di chi guarda,
né il ritardo di rete: su Internet va aggiunto circa metà del ping. Il contenuto di prova si comprime
molto bene: video e giochi richiedono più banda (il limite automatico per 1440p60 è circa 19 Mbit/s).

Trasferimento file in loopback: 24 MiB a 25–49 MiB/s nelle diverse esecuzioni.

### Consumi dell'applicazione (due istanze reali)

| Situazione | CPU (% di un core) | Memoria privata |
|---|---|---|
| Aperta, inattiva | 0,05 | 70 MiB |
| Nell'area di notifica | 0,00 | 70 MiB |
| Sessione con schermo quasi fermo, lato controllato | 0,8 | 180 MiB |
| Sessione con schermo quasi fermo, lato controllo | 1,6 | 126 MiB |
| FeliDeskServer inattivo | – | 3 MiB |

## Prove sull'interfaccia (applicazione reale, due istanze, server locale)

Le finestre sono state catturate e azionate tramite messaggi di Windows.

Verificati: schermata iniziale in italiano e inglese; primo avvio con riquadro di configurazione e
applicazione di un invito; Dispositivi; Impostazioni (generale, sicurezza, rete); finestra di
richiesta con codice di verifica identico sui due lati; sessione con video; barra strumenti,
statistiche, menu qualità, chat nei due sensi, pannello file e navigazione del PC remoto, salvataggio
schermata, pannello permessi, indicatore, schermata di fine sessione; dimensione minima 760 × 560.

Verificati end-to-end:
- un clic remoto sul pulsante **Disconnetti** dell'indicatore viene **ignorato**;
- la combinazione reale **Ctrl+Alt+F12** chiude la sessione;
- l'interruttore *Avvia con Windows* scrive e rimuove la voce di avvio;
- installer: installazione silenziosa, aggiornamento con programma aperto, disinstallazione senza
  residui nella cartella, nel registro e nel menu Start; finestra interattiva e sua chiusura.

## Icone e notifiche

Tutte le icone derivano da `resources/logo/felidesk.svg` (da 32 px in su) e `felidesk-small.svg`
(16–30 px). `python scripts/make_icon.py --check` verifica a ogni dimensione bordi laterali netti,
allineati ai pixel, e simmetria.

| Verifica | Esito |
|---|---|
| `felidesk.ico`: 16, 20, 24, 28, 30, 32, 36, 40, 48, 56, 60, 64, 72, 80, 96, 128, 256 px | generato |
| PNG: 16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512, 1024 px | generati |
| Le 17 immagini incorporate in FeliDesk, server, setup e programma di rimozione | presenti |
| Icone della finestra (scala 100 %) | 16 × 16 e 32 × 32 esatte |
| Notifica reale, installazione predefinita | intestazione e immagine nitide; il clic apre la finestra |
| Notifica reale, copia portable su D: | logo nell'intestazione, nessuna immagine sgranata; il clic apre la finestra |

Comportamento di Windows rilevato con un programma di prova: per le notifiche classiche, fuori da
alcune cartelle del profilo utente (anche con l'installazione predefinita) Windows ignora
l'immagine fornita e rimpicciolisce male l'icona a 256 px, con bordi scalettati. Per questo la
versione installata usa le notifiche moderne (toast) con un'immagine alla dimensione esatta.

Non verificati: scale diverse da 100 % (le dimensioni sono calcolate dalla scala, ma non osservate),
Windows 10, tema chiaro delle notifiche, icona nell'area di notifica vista a schermo (era nel menu
delle icone nascoste).

## Difetti trovati con le prove e corretti

1. Coordinate errate di un pixel sui monitor a sinistra del principale.
2. L'opzione "solo relay" non garantiva il percorso tramite relay: rimossa.
3. Finestra di sessione senza video (flag errato sulla texture): corretto e coperto da un test.
4. Barra della sessione con il pulsante di disconnessione tagliato.
5. Consumo inutile da ridisegni continui (4 % di un core da inattivo; indicatore animato).
6. Installer che restava in memoria dopo la chiusura.
7. Percorsi di rete accettati nelle richieste di file remote.
8. Opzione H.265 mostrata anche quando il PC non poteva decodificarlo.

## NON verificato

Queste funzioni o condizioni **non sono state provate**; vanno controllate con il tuo amico.

- **Collegamento tra due computer e tra reti diverse** (Internet, NAT, CGNAT, IPv6, relay remoto):
  sono provati solo il collegamento locale, la scoperta STUN e il funzionamento del relay in locale.
- Perdita di pacchetti, latenza elevata, banda ridotta: l'adattamento del bitrate non è stato misurato.
- Windows 10; scale dello schermo diverse da 100 %; più monitor; schermi 4K, ruotati o HDR.
- Intel Quick Sync (nessuna GPU Intel disponibile); H.265 (manca il decodificatore); AMD AMF è
  provato solo in codifica.
- Ascolto reale dell'audio remoto (provata solo la catena con uscita silenziata).
- Appunti condivisi tra due PC distinti (sullo stesso PC condividono gli stessi appunti).
- Trascinamento di file e finestre di scelta file, schermo intero, menu dell'icona di notifica,
  combinazioni di tasti dal menu, cattura di tasto Windows/Alt+Tab dalla tastiera fisica.
- Accesso non presidiato dopo un riavvio; sessioni di lunga durata (oltre pochi minuti).
- Server con certificato TLS (`wss://`).
- Verifica di sicurezza indipendente.

## Checklist consigliata per la prima prova a due

1. Installate la stessa versione e configurate il server (guida, capitolo 2).
2. Provate prima dalla stessa rete, poi da reti diverse (per esempio hotspot del telefono).
3. Nelle statistiche controllate *Percorso*: "Diretto (P2P)" o "Tramite relay".
4. Provate video in movimento, audio, tastiera italiana (AltGr), un file grande e gli appunti.
5. Staccate la rete per 20 secondi e verificate la riconnessione.
