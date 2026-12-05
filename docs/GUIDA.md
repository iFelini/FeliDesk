# FeliDesk – Guida all'uso

FeliDesk permette a te e a un amico di vedere e controllare a distanza i rispettivi PC con Windows.
È gratuito, senza account, pubblicità o limiti. Schermo, audio, comandi, file e chat viaggiano
cifrati direttamente tra i due computer.

**Requisiti:** Windows 10 (versione 1809 o successiva) o Windows 11, a 64 bit. Nelle edizioni "N" di
Windows serve il *Media Feature Pack*.

---

## 1. Installazione

| Pacchetto | Come si usa |
|---|---|
| `FeliDesk-Setup-1.14.0.exe` | Installa per l'utente corrente (non servono diritti di amministratore), crea il collegamento nel menu Start e si rimuove da *Impostazioni › App*. |
| `FeliDesk-1.14.0-portable.zip` | Estrai tutta la cartella e avvia `FeliDesk.exe`. Dati e identità restano nella sottocartella `data`. |

Il programma non è firmato con un certificato commerciale: Windows SmartScreen può mostrare
"Windows ha protetto il PC". Se il file proviene da te (controlla l'impronta in `SHA256SUMS.txt`),
scegli *Ulteriori informazioni › Esegui comunque*.

Se Windows chiede di consentire FeliDesk nel **firewall**, consenti le reti private (e le reti
pubbliche solo se ospiti il server e vuoi collegamenti da Internet).

Conviene che entrambi installiate la stessa versione. La versione installata può aggiornarsi con il
tasto **Aggiorna**, senza alcun account (vedi [AGGIORNAMENTI.md](AGGIORNAMENTI.md)). Si può anche
avviare a mano il nuovo setup. In entrambi i casi
identità, ID, impostazioni e server restano.

## 2. Primo collegamento: il server di rendezvous

Per trovarsi tramite ID, i due PC devono parlare con lo stesso **server di rendezvous**: un piccolo
programma che li mette in contatto e non vede i contenuti. Basta una di queste soluzioni.

### A. Uno dei due ospita il server dentro FeliDesk
1. Sul PC che ospita: nella schermata iniziale premi **Ospita su questo PC** (oppure
   *Impostazioni › Rete › Ospita su questo PC › Applica*).
2. In *Impostazioni › Rete › Inviti* compare l'elenco degli inviti. Invia all'amico quello adatto:
   - indirizzo `192.168.x.x` o `10.x.x.x`: stessa rete di casa;
   - indirizzo pubblico: da Internet (vedi sotto);
   - indirizzo tra parentesi quadre: IPv6.
3. L'amico incolla l'invito nel riquadro **Usa invito**.

L'invito contiene la chiave del server: invialo solo all'amico, in privato.

**Da Internet** il PC che ospita deve essere raggiungibile:
1. sul router inoltra verso quel PC la porta **TCP 21116**, la porta **UDP 21116** e le porte
   **UDP 49160–49200**;
2. in *Impostazioni › Rete* premi **Rileva** (o scrivi il tuo IP pubblico o un nome DNS dinamico)
   e poi **Applica**;
3. invia l'invito con l'indirizzo pubblico.

### B. Server separato
`FeliDeskServer.exe` può girare su un altro PC Windows sempre acceso o su un server Windows. Vedi
[SERVER.md](SERVER.md).

### Se siete dietro CGNAT
Alcuni operatori (spesso mobile o FTTH con IP condiviso) non assegnano un IP pubblico: l'inoltro
delle porte non funziona. Indizio: l'indirizzo WAN mostrato dal router è diverso da quello rilevato
da **Rileva**, oppure inizia con `100.64`–`100.127`. Possibilità:
- fate ospitare il server a chi dei due ha un IP pubblico;
- usate **IPv6**, se entrambi lo avete (invito tra parentesi quadre, porte aperte nel firewall del router);
- usate un server esterno raggiungibile (VPS, anche a pagamento) con FeliDeskServer;
- usate una VPN personale tra i due PC e l'invito con l'indirizzo della VPN.

Senza almeno un punto raggiungibile da entrambi non è possibile stabilire il collegamento: nessun
software può aggirarlo.

## 3. Collegarsi

1. Fatti dire l'**ID** (9 cifre) dell'altro computer e scrivilo in **Connetti**.
2. Scegli come autenticarti:
   - **Chiedi conferma**: l'altro vede la richiesta e decide;
   - **Codice**: scrivi anche il codice temporaneo mostrato sull'altro PC. Dimostra che sei tu e
     protegge da intercettazioni; di norma la conferma resta richiesta;
   - **Password**: accesso non presidiato, se il proprietario lo ha attivato.
3. Spunta **Solo visualizzazione** se non vuoi controllare mouse e tastiera.
4. Alla richiesta, confrontate a voce il **codice di verifica** a 6 cifre: deve essere identico sui
   due schermi.

### Chi riceve la richiesta
La finestra mostra nome, ID, codice di verifica e impronta della chiave. Scegli i permessi (schermo,
mouse e tastiera, audio, **Accesso al File System**, **Cartella condivisa**, appunti) e premi
**Accetta** o **Rifiuta**. L'**audio** e l'**Accesso al File System** sono spenti in partenza: li accendi quando
servono, oppure lo rendi proposto in *Impostazioni › Sicurezza*. Senza risposta la richiesta
scade dopo 60 secondi.

La casella **Autorizza questo dispositivo…** gli permette di entrare in futuro senza conferma; si
revoca in *Dispositivi › Autorizzati*.

### Durante la sessione, sul PC controllato
In alto compare sempre l'**indicatore rosso**, con:
- **Permessi** (modificabili subito), **Chat**, **File**, **Disconnetti**;
- nei permessi, le schede **Completo** (tutto tranne l'accesso a tutti i file), **Solo guardare**,
  **Con controllo** e **Personalizzato**, sopra sei riquadri: quelli accesi sono in blu;
- la freccia in su lo **riduce** a una piccola pillola con il punto rosso (la freccia in giù lo riapre);
- si **trascina** da qualunque punto che non sia un pulsante, aperto o ridotto (passandoci sopra
  compaiono sei puntini): si **aggancia ai bordi** e non esce dallo schermo; con più schermi, per
  passare all'altro spingi il mouse deciso oltre il bordo;
- scorciatoia di emergenza **Ctrl+Alt+F12**: interrompe immediatamente la sessione.

Anche chi è collegato può spostarlo, ma non ridurlo né riaprirlo.

**I due puntatori:** quando chi è collegato ha il permesso di controllo, il puntatore di Windows di
questo PC diventa la freccia di FeliDesk, un po' più piccola di quella di Windows, con il colore di
chi la sta usando: **arancione** tu, **blu** l'altra persona. È di colore **acceso** mentre si muove e
**sbiadito** dopo due secondi fermo, e solo allora compare accanto il nome. Dell'altra persona vedi la
freccia sbiadita nel punto in cui ha lasciato il suo mouse, col nome quando è ferma. Nomi e
frecce aggiuntive li vedi solo tu: non entrano nell'immagine inviata e i clic li attraversano. Il nome
è quello che hai dato a quel computer in **Dispositivi**, altrimenti il *Nome di questo computer*
impostato sull'altro PC.

Anche le altre forme del puntatore (testo, mano, ridimensionamento) prendono lo stesso colore; quelle
animate di attesa restano di Windows, come i puntatori disegnati da giochi e altri programmi. Alla
fine della sessione tornano quelli di prima. Se FeliDesk viene chiuso di forza durante una sessione, i
puntatori colorati restano fino al suo avvio successivo (o finché esci da Windows).

**Precedenza al tuo mouse:** appena muovi il mouse, clicchi o usi la rotellina, il mouse di chi è
collegato viene ignorato finché il tuo non resta fermo per due secondi (la sua tastiera continua a
funzionare). Un tremolio di uno o due pixel non conta. Vale per mouse e touchpad fisici di questo PC:
i movimenti fatti da altri programmi, per esempio un altro software di controllo remoto, non contano.

**Per chi si collega:** il proprio puntatore è **blu**, quello del proprietario **arancione** con il
nome del suo computer quando è fermo, nel punto in cui lo ha lasciato. Il puntatore in uso è acceso, quello fermo
sbiadito: mentre il proprietario usa il mouse il tuo si sbiadisce e compare un avviso. Servono entrambi i PC con la versione 1.9.0 o successiva.

Anche la **barra di chi si collega** si trascina da un punto libero (compaiono i sei puntini) e si
aggancia ai bordi della finestra, sia aperta sia ridotta.

Chi controlla da remoto **può usare FeliDesk** sul PC controllato per le cose innocue: spostarsi tra
le pagine, chattare, inviare file (se ha il permesso), cambiare le preferenze video e la lingua,
disconnettersi. Restano riservate a chi è davanti al PC (compare un avviso): accettare richieste,
permessi, impostazioni di sicurezza, di rete e generali, la pagina **Rete** (contiene la chiave del
server), nuovi collegamenti verso altri computer, dispositivi autorizzati, accettare file offerti e
chiudere il programma.

**Spegnimento:** chi ha il permesso di controllo può spegnere, riavviare o sospendere il PC
controllato, come chi vi è seduto davanti. FeliDesk non lo impedisce.

## 4. Barra della sessione

| Pulsante | Funzione |
|---|---|
| Monitor (se più di uno) | Sceglie lo schermo remoto |
| Freccia / occhio | Controllo completo o sola visualizzazione |
| Cursori | Qualità (Auto, Fluida, Nitida, Risparmio), risoluzione, 30/60/120/144 fps, H.265 se disponibile |
| Altoparlante | **Volume**: volume generale e mixer delle applicazioni (vedi sotto) |
| Appunti | Appunti condivisi (testo e immagini) |
| Chat | Messaggi |
| Cartella | **File**: trasferimenti, PC remoto e cartella condivisa |
| Fotocamera | Salva una schermata in *Immagini\FeliDesk* |
| Tastiera | Modo della tastiera; invia Windows, Alt+Tab, Gestione attività, Win+D, Win+R, Alt+F4 |
| Grafico | Statistiche reali: risoluzione, fps, bitrate, latenza, ping, percorso (diretto o relay) |
| Cornice | Schermo intero (anche **Ctrl+Alt+Invio**) |
| Freccia su | Nasconde la barra |
| Pulsante rosso | Disconnette |

**120 e 144 fps** servono una scheda video con codificatore hardware, un monitor sul PC controllato
con frequenza almeno pari, e più banda: in prova, a 1440p, circa 21 Mbit/s in invio a 120 fps e
25 Mbit/s a 144 fps (contro 13 a 60). Con una linea più lenta usa 60 fps o una risoluzione minore;
in qualità *Auto* FeliDesk torna da solo a 60 fps se la banda non basta. Entrambi dovete avere la
versione 1.1.0.

**Linee lente e finestre trascinate:** chi guarda conferma i fotogrammi ricevuti e il PC controllato
ne tiene in viaggio solo pochi. Se la linea non basta calano la nitidezza e, in parte, i fotogrammi,
invece di accumularsi secondi di ritardo. Servono entrambi i PC con la versione 1.12.0; con una
versione più vecchia dall'altra parte il miglioramento è solo parziale. Durante un trasferimento di
file pesante il video può comunque rallentare.

Quando controlli il PC remoto, anche il tasto Windows e Alt+Tab vengono inviati al remoto.
**Ctrl+Alt+Canc** non può essere inviato.

### Volume e mixer

Il pulsante con l'altoparlante apre il riquadro del volume. Tutto quello che regoli cambia **solo
quello che senti tu**: al PC controllato si continua a sentire come prima.

- **Volume generale:** cursore e tasto per togliere l'audio.
- **Mixer applicazioni:** si espande e mostra le applicazioni che usano l'audio sul PC remoto (il
  punto verde indica quelle che stanno suonando), ognuna con il suo cursore e il suo muto.

Le scelte vengono ricordate per quel computer e applicate alle connessioni successive. Da sapere:

- il mixer richiede la versione 1.7.0 su entrambi i PC e un Windows capace di catturare le singole
  applicazioni (provato su Windows 11); altrimenti resta il volume generale;
- se chi è al PC controllato abbassa o silenzia un'applicazione nel mixer di Windows, la senti
  abbassata o muta anche tu;
- mentre qualche applicazione è regolata, i **suoni di sistema** di Windows non vengono trasmessi;
- un programma avviato da un altro che sta usando l'audio condivide con quello la stessa voce
  (per esempio "Discord + Firefox");
- le applicazioni compaiono quando Windows le elenca nel proprio mixer.

### Layout di tastiera diversi

Non serve installare né cambiare nulla. FeliDesk confronta il tuo layout con quello in uso sul PC
controllato (nel menu **Tastiera** della barra leggi quale caso vale):

- **stesso layout:** i tasti arrivano come tasti;
- **layout diversi** (*Automatica*): sul PC controllato compaiono **i caratteri che scrivi tu**,
  accenti, AltGr e Blocco maiuscole compresi. Le scorciatoie (Ctrl+C, Ctrl+Z…) e i tasti speciali
  (Invio, frecce, F1…) restano tasti.

Scegli **Tasti fisici** se un gioco o un programma non reagisce: ogni tasto viene letto con il
layout dell'altro PC. Limiti: con layout diversi i programmi che leggono la posizione dei tasti
(molti giochi) non vedono le lettere in modo *Automatica*; gli editor per cinese, giapponese e
coreano non sono supportati. Serve la versione 1.3.0 su entrambi i PC.

## 5. File

Ci sono due permessi, indipendenti:

| Permesso | Cosa può fare l'altro |
|---|---|
| **Accesso al File System** | Sfogliare e scaricare i file di tutto il computer e inviarne (arrivano nella cartella dei file ricevuti). |
| **Cartella condivisa** | Vedere, scaricare e caricare file **soltanto** nella cartella di quella sessione. Non vede dove si trova. |

**La cartella di ogni sessione:** non serve preparare nulla. Per ogni sessione con il permesso,
FeliDesk crea una cartella con data, ora e nome di chi si collega (per esempio
`2026-11-29 17.06.12 - PC di Marco`) dentro *Documenti\FeliDesk Condivisa*. Chi si collega vede
solo quella, all'inizio vuota; una riconnessione automatica continua nella stessa.

- **Sul PC controllato:** nell'indicatore rosso apri **File** e premi il riquadro **Cartella di
  questa sessione**: mettici i file da dare, e lì arrivano quelli caricati dall'altro.
- **Sul PC che controlla:** il pulsante **File** apre le schede che i permessi consentono:
  **Trasferimenti**, **PC remoto** (con l'Accesso al File System) e **Cartella condivisa**. In
  quest'ultima, **Scarica** prende gli elementi selezionati e **Carica qui** (o il trascinamento) li
  mette nella cartella aperta. Il riquadro **Cartella di questa sessione** apre, sul tuo PC, la
  cartella dove finisce ciò che ricevi: *Download\FeliDesk\<data e nome>*.

La posizione della cartella condivisa si cambia in *Impostazioni › Sicurezza* (**Scegli cartella**,
o **Predefinita** per tornare a quella di FeliDesk). Non si possono usare un disco intero né le
cartelle di Windows, dei programmi o dei dati delle applicazioni. I collegamenti (scorciatoie di
cartella, *junction*) che portano fuori non vengono mostrati né seguiti. Le cartelle delle sessioni
restano finché non le cancelli.

### File nella chat

Nella chat premi la **graffetta**, oppure trascina un file sulla chat aperta. Le **immagini** (PNG,
JPG, GIF, BMP, WEBP fino a 20 MB) arrivano subito e si vedono nella conversazione; un clic le apre.
Gli altri file (fino a 200 MB) compaiono con i pulsanti **Salva** e **Rifiuta**. Ciò che arriva
dalla chat finisce nella sottocartella *Chat* della cartella di quella sessione.

La chat con i suoi allegati **non richiede i permessi sui file**: chi è collegato può sempre
inviarti allegati, ma solo lì. Gli allegati restano visibili finché dura la sessione.

## 6. Accesso non presidiato

*Impostazioni › Sicurezza › Accesso non presidiato*: attivalo, imposta una password di almeno 10
caratteri e scegli i permessi. Attiva anche *Generale › Avvia FeliDesk con Windows*.

Limiti: dopo un riavvio serve che l'utente abbia effettuato l'accesso a Windows (FeliDesk non è un
servizio di sistema), e il PC non deve essere in sospensione.

## 7. Riconnessione, preferiti, cronologia

Se la rete cade, chi controlla tenta di ricollegarsi per circa 2 minuti senza richiedere una nuova
conferma. Chiudendo la sessione da uno dei due lati, la riconnessione è annullata.

I computer collegati compaiono in **Computer** (stella = preferito). In **Dispositivi** puoi
rinominarli, eliminarli e controllare l'impronta della chiave.

## 8. Risoluzione dei problemi

| Problema | Cosa controllare |
|---|---|
| "Server assente" | Il server è acceso? Indirizzo e porta corretti? Firewall e inoltro porte? |
| "Chiave errata" | Usate l'invito aggiornato (la chiave può essere stata cambiata). |
| "Il computer non è in linea" | ID corretto, FeliDesk aperto sull'altro PC, stesso server. |
| "Impossibile stabilire il collegamento diretto" | Attivate il relay sul server e aprite UDP 49160–49200; verificate che la rete non blocchi UDP. |
| "L'orologio è sbagliato" | Sincronizzate data e ora in Windows (tolleranza 10 minuti). |
| "La chiave di sicurezza è cambiata" | L'altro ha reinstallato o cambiato PC? Verificate a voce, poi eliminate il dispositivo e riconnettetevi. |
| Schermo fermo o nero | Sul PC controllato c'è la richiesta UAC o la schermata di blocco: non sono controllabili (vedi limiti). |
| Clic ignorati su alcune finestre | Il programma è eseguito come amministratore: Windows impedisce l'input da processi normali. |

Il registro è in *Impostazioni › Informazioni › Cartella dati e registro* (`felidesk.log`).

## 9. Limitazioni note

- **Schermata UAC, schermata di blocco e Ctrl+Alt+Canc** non sono accessibili: FeliDesk non installa
  servizi di sistema e non aggira le protezioni di Windows.
- Le finestre **eseguite come amministratore** non ricevono mouse e tastiera remoti.
- Una sola sessione **in entrata** alla volta; fino a 4 sessioni in uscita.
- Il relay usa solo **UDP**: le reti che bloccano UDP (alcune reti aziendali o pubbliche) non sono supportate.
- **H.265** richiede un codificatore HEVC sul PC controllato e le *Estensioni video HEVC* su chi guarda.
  AV1 non è supportato.
- Schermi **HDR**: i colori trasmessi possono risultare diversi dall'originale.
- L'audio remoto è quello del dispositivo di uscita predefinito; sul PC controllato continua a sentirsi.
- La risoluzione massima di codifica è 4096 × 2304.
- Nella versione **portable** le notifiche mostrano il logo solo nell'intestazione (senza immagine
  grande): Windows consente le notifiche con immagine solo ai programmi installati, con collegamento
  nel menu Start. Se avevi già avviato una copia precedente dalla stessa cartella, Windows può
  conservare la vecchia icona piccola: sposta il programma in un'altra cartella per aggiornarla.
- La versione portable non trasferisce l'identità su un altro PC o account (la chiave è protetta da Windows).

## 10. Rimozione

*Impostazioni di Windows › App › FeliDesk › Disinstalla*. Identità e impostazioni
(`%APPDATA%\FeliDesk`) restano, salvo spuntare l'opzione per eliminarle. Versione portable: chiudi il
programma ed elimina la cartella (disattiva prima l'avvio con Windows, se attivato).
