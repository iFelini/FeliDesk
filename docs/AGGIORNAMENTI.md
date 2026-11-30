# FeliDesk – aggiornamenti

Dalla versione 1.5.0 FeliDesk installato controlla se nella repository **maxim-cognigni/FeliDesk**
c'è una versione più nuova e la installa quando premi **Aggiorna**. Niente si installa da solo.

**Spostamento della repository:** fino alla 1.12.0 il programma cercava in *iFelini/FeliDesk* e non
accetta i file del nuovo indirizzo: dice che non ci sono versioni nuove. La **1.12.1 va installata a
mano** una volta su entrambi i PC; le successive arrivano di nuovo col tasto **Aggiorna**.

## Usarli

La **prima volta** la 1.5.0 si installa a mano, avviando il setup, su entrambi i PC.

1. Apri *Impostazioni › Informazioni*, sezione **Aggiornamenti**, e premi **Accedi con GitHub**.
2. Compare un codice: premi **Apri GitHub** (il codice viene anche copiato), incollalo e conferma.
   Usa il tuo account GitHub, che deve poter vedere la repository.
3. Quando esce una versione nuova compare un riquadro nella schermata iniziale, con una notifica.
   Premi **Aggiorna**: FeliDesk scarica il setup, ne verifica la firma, lo installa e si riavvia.
   Se c'è una sessione in corso serve un secondo clic, perché verrà interrotta.

Se la versione nuova viene trovata appena avviato il programma, un riquadro chiede se aggiornare.
Con **Non mostrare più** non lo chiede più; si riattiva con *Chiedi all'avvio se aggiornare*.
Dopo ogni aggiornamento compaiono le **novità** (aggiunte, correzioni, rimozioni): chiuse una volta,
non tornano fino all'aggiornamento successivo; si rileggono da *Informazioni › Novità*.

ID, identità, impostazioni e server restano. Il controllo avviene poco dopo l'avvio e poi ogni
6 ore; **Controlla ora** lo ripete subito. **Esci da GitHub** elimina l'accesso da quel PC.

La versione portable e le copie avviate da altre cartelle non si aggiornano da sole.

| Messaggio | Cosa fare |
|---|---|
| "Accesso scaduto" | Accedi di nuovo (succede, per esempio, dopo molti mesi senza aprire FeliDesk). |
| "Nessuna versione visibile" | Deve esserci almeno una release pubblicata; se la repository è privata, l'account deve poterla vedere e l'app GitHub deve esservi installata. |
| "File rifiutato: la firma non corrisponde" | Il file è stato cancellato senza installare nulla: controlla i file allegati alla release. |

## Pubblicare una versione (solo chi ha la chiave di firma)

1. Aumenta il numero di versione in `CMakeLists.txt` e `resources\app.manifest`, aggiungi le novità in
   `src\ui\changelog.cpp` (il test `news` lo controlla) e fai il commit.
2. Esegui:

```powershell
.\scripts\publish.ps1
```

Lo script compila, crea il setup, lo firma e invia codice e tag `v<versione>`. Se la GitHub CLI è
installata (nel PATH o in `%LOCALAPPDATA%\Programs\GitHubCLI`) e hai fatto `gh auth login`, usa quell'accesso per l'invio e crea anche la release. Altrimenti Git chiede le credenziali e lo script mostra
l'indirizzo della pagina: allega **entrambi** i file, `FeliDesk-Setup-<versione>.exe` e
`...exe.sig`, e premi **Publish release**. I nomi dei file e il tag non vanno cambiati.

La GitHub CLI può conservare il suo accesso in chiaro in `%APPDATA%\GitHub CLI\hosts.yml`; per
toglierlo: `gh auth logout`.

Con `-NoPush` compila e firma soltanto.

## La chiave di firma

- Privata: `%APPDATA%\FeliDesk-Publisher\update-key.bin`. Non va mai messa nel progetto né inviata.
- Pubblica: `resources\update-key.pub`, inserita nel programma.
- La chiave privata è protetta dall'account Windows: **copiata su un altro PC o account, o dopo una
  reinstallazione di Windows, non è utilizzabile**. Una copia del file serve solo se la cancelli per
  errore sullo stesso account.
- Se la perdi: crea una chiave nuova, sostituisci `update-key.pub`, pubblica la versione successiva e
  installala **a mano** una volta su entrambi i PC.

```powershell
.\build\Release\bin\felidesk_sign.exe key "$env:APPDATA\FeliDesk-Publisher\update-key.bin"
```

Il comando crea la chiave solo se manca e mostra la parte pubblica.

## App GitHub

L'accesso usa l'app GitHub **FeliDesk** dell'organizzazione iFelini: *Device Flow* attivo, webhook
spento, un solo permesso (*Contents: sola lettura*), disponibile solo all'account iFelini. Non ha
client secret né chiave privata, e non ne servono. Il suo Client ID, che non è un segreto, è in
`resources\update-client-id.txt`.

La repository ora è di **maxim-cognigni** ed è pubblica. Se tornasse privata, quell'app non potrebbe
esservi installata: servirebbe un'app creata da (o resa disponibile a) quell'account, con il nuovo
Client ID nel programma.
