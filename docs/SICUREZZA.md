# FeliDesk – modello di sicurezza

## Identità
- Alla prima esecuzione ogni PC genera una coppia di chiavi **ECDSA P-256** (Windows CNG). La chiave
  privata è salvata cifrata con **DPAPI**, legata all'account Windows.
- L'**ID** di 9 cifre è derivato dalla chiave pubblica con PBKDF2-SHA256 (100 000 iterazioni). È un
  indirizzo, non una prova di identità: 9 cifre non bastano a escludere che qualcuno cerchi una
  seconda chiave con lo stesso ID (la derivazione lenta lo rende costoso, non impossibile).
  L'autenticità si basa sui punti seguenti.

## Avvio della connessione
- Ogni messaggio di segnalazione è **firmato** dal mittente e include destinatario, orario (±10 minuti)
  e numero usa-e-getta: manomissioni, falsi mittenti e **replay** vengono scartati.
- La firma copre l'SDP con l'**impronta del certificato DTLS**: il server non può inserirsi nel canale.
- Alla prima connessione riuscita chi controlla memorizza la chiave del computer remoto
  (**key pinning**). Se cambia, la connessione viene rifiutata.

## Canale
- Trasporto **WebRTC**: DTLS 1.2 (Mbed TLS) con SCTP. Tutto il traffico (video, audio, comandi, file,
  appunti, chat) è cifrato **end-to-end**, anche quando passa dal relay.

## Autenticazione reciproca
- **Codice di verifica** a 6 cifre derivato da chiavi, impronte DTLS e numeri casuali di entrambi,
  con *commit-reveal*: nessuna delle parti (né un intermediario) può sceglierlo. Confrontarlo a voce
  rivela un intermediario che si spacci per l'altro con una chiave diversa.
- **Codice temporaneo** e **password** usano **EC J-PAKE** (Mbed TLS): il segreto non viene mai
  trasmesso, chi intercetta non può provarlo offline, e la conferma è legata al canale cifrato.
  Entrambe le parti dimostrano di conoscerlo.
- La password non presidiata viene trasformata con PBKDF2-SHA256 (200 000 iterazioni, legata alla
  chiave del computer) e il risultato è salvato cifrato con DPAPI. La password non è memorizzata.
- Dopo 5 tentativi falliti gli accessi con codice/password si bloccano per tempi crescenti (da 1
  minuto a 1 ora); dopo 3 codici errati il codice cambia. Un tentativo alla volta.

## Autorizzazioni
- Senza un'autorizzazione esplicita **ogni richiesta attende il proprietario**; il pulsante *Accetta*
  si attiva dopo un breve ritardo e non è mai predefinito.
- Permessi separati per schermo, mouse/tastiera, audio, file e appunti, verificati **sul computer
  controllato** e modificabili durante la sessione.
- L'accesso non presidiato è disattivato in origine. I dispositivi autorizzati sono elencati e
  revocabili; l'elenco è salvato cifrato con DPAPI.
- La riconnessione automatica usa un gettone casuale in memoria, valido per la stessa chiave e per
  pochi minuti; viene annullato quando una delle parti chiude volontariamente la sessione.

## Controllo da parte del proprietario
- Indicatore sempre in primo piano durante ogni sessione, non chiudibile: si può solo ridurre a una
  pillola, sempre visibile e dentro lo schermo. Chi è collegato può spostarlo, ma non ridurlo.
- I puntatori con i nomi mostrati sul PC controllato sono esclusi dall'immagine inviata e non
  intercettano il mouse.
- Mentre il controllo è consentito, FeliDesk sostituisce temporaneamente i puntatori di sistema di
  Windows con le versioni colorate (`SetSystemCursor`, senza scrivere nel registro) e li ripristina alla
  fine. Un file `pointer.changed` nella cartella dei dati segnala la modifica: se esiste all'avvio, i
  puntatori vengono ripristinati. Chi guarda riceve le forme originali.
- Il mouse del proprietario ha la precedenza: finché lo usa, e per due secondi dopo, movimenti, clic
  e rotellina di chi è collegato vengono ignorati. Non è una misura contro un utente ostile con la
  tastiera: per fermarlo ci sono *Disconnetti* e Ctrl+Alt+F12.
- **Ctrl+Alt+F12**, pulsante *Disconnetti* e menu dell'icona di notifica interrompono subito.
- Nelle finestre di FeliDesk chi controlla da remoto può usare solo un elenco ristretto di comandi
  (navigazione, chat, file entro il permesso, preferenze video, disconnessione); tutto il resto,
  compreso ciò che verrà aggiunto in futuro, è riservato. Durante il controllo remoto un'azione
  riservata richiede mouse, tastiera o tocco **fisici**: sono respinti anche l'input iniettato da
  altri programmi e i messaggi inviati direttamente alle finestre.
- Nessuna modalità invisibile, nessun servizio di sistema, nessun aggiramento di UAC o blocco schermo.

## File e appunti
- **Cartella condivisa:** chi si collega vede soltanto la cartella creata per la sua sessione. I
  percorsi viaggiano in forma relativa (`share:...`); ogni accesso è controllato sul percorso reale
  del file aperto, quindi `..`, percorsi assoluti e *junction* che escono dalla cartella vengono
  rifiutati, in lettura e in scrittura. Come base sono escluse le cartelle di sistema, dei
  programmi, dei dati delle applicazioni e di FeliDesk, e i dischi interi. Un collegamento fisico
  (*hard link*) creato da te dentro la cartella resta accessibile.
- **Allegati della chat:** non richiedono i permessi sui file. Finiscono solo nella
  sottocartella *Chat* della cartella di sessione, un file alla volta, massimo 200 MB; senza conferma arrivano solo
  immagini fino a 20 MB (al massimo 60 per sessione). L'anteprima usa i decodificatori di Windows.
  Chi controlla da remoto non può accettare allegati né, senza *Accesso al File System*, inviarne
  dal PC controllato.
- Percorsi ricevuti convalidati (niente percorsi assoluti, `..`, nomi riservati, flussi alternativi),
  nessuna sovrascrittura, verifica SHA-256, contrassegno "proveniente da Internet".
- I contenuti degli appunti che i gestori di password marcano come privati non vengono inviati.

## Aggiornamenti
- Solo la copia installata li usa; chi controlla il PC da remoto non può usare i comandi di
  aggiornamento.
- Le versioni vengono lette dalla repository pubblica senza accedere ad alcun account: dalla 1.12.1
  FeliDesk non conserva più accessi a GitHub e cancella quello salvato dalle versioni precedenti.
  GitHub vede l'indirizzo IP di chi controlla gli aggiornamenti.
- Il setup viene avviato solo se ha una firma ECDSA P-256 valida, fatta dalla chiave di chi pubblica,
  su versione e contenuto: un file alterato, firmato con un'altra chiave o di un'altra versione viene
  rifiutato. Le versioni più vecchie o uguali non vengono proposte.
- Chi possiede la chiave di firma può far installare qualsiasi programma a chi preme **Aggiorna**.

## Audio
- Con il permesso **Audio**, quando chi guarda apre il mixer riceve i nomi delle applicazioni che
  usano l'audio sul PC controllato. Senza quel permesso non riceve né audio né nomi.
- Le scelte del mixer cambiano solo ciò che viene inviato: non toccano il mixer di Windows.

## Dati ricevuti e librerie
- I messaggi JSON ricevuti (server, avvio connessione, sessione, file, GitHub) sono limitati a 32
  livelli di annidamento prima di essere letti: oltre vengono ignorati. Fino alla 1.5.0 un messaggio
  molto annidato poteva chiudere il programma.
- Le librerie di Windows vengono caricate solo da System32, anche quelle necessarie all'avvio: una
  DLL messa accanto al programma o al setup viene ignorata (dalla 1.6.0).
- Dalla 1.12.1 ciò che arriva dal PC controllato è limitato anche così: il numero del monitor resta
  nell'elenco ricevuto e i pezzi di video non ancora completi occupano al massimo 64 MB.

## Server di collegamento
- Dalla 1.12.1 i limiti valgono da quando la connessione viene accettata: 16 per indirizzo, 128 non
  ancora registrate in tutto (la più vecchia lascia il posto) e 256 complessive. Chi dispone di molti
  indirizzi e riapre connessioni di continuo può ancora disturbare i nuovi collegamenti.

## Limiti da conoscere
- **Chi ha il permesso di controllo ha, di fatto, i tuoi poteri sul PC** (può avviare programmi e
  modificare file con il tuo account, compresi i file di configurazione di FeliDesk). Concedilo solo a
  persone di cui ti fidi.
- La protezione delle finestre di FeliDesk non può impedire azioni indirette di chi controlla il PC
  con altri programmi (per esempio modificare i file di FeliDesk). Gli strumenti locali che simulano
  mouse o tastiera (tastiera su schermo, rimappatori) sono respinti sui comandi riservati mentre una
  sessione di controllo è attiva.
- **Spegnimento, riavvio e sospensione non sono bloccati**: chi ha il permesso di controllo può
  eseguirli.
- Un malware già presente nel tuo account può leggere ciò che leggi tu, DPAPI inclusa.
- Il server di rendezvous vede i metadati (ID, IP, orari).
- Chi conosce la chiave del server può tentare di inviarti richieste di connessione (limitate in
  frequenza); le puoi disattivare in *Impostazioni › Sicurezza*.
- Il codice non è stato sottoposto a una verifica di sicurezza indipendente.
