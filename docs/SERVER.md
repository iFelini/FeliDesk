# FeliDeskServer – rendezvous e relay personali

`FeliDeskServer.exe` è il server di rendezvous (segnalazione) con relay STUN/TURN integrato. La stessa
funzione è disponibile dentro FeliDesk (*Impostazioni › Rete › Ospita su questo PC*).

## Cosa fa e cosa vede

| Fa | Non può |
|---|---|
| Registra gli ID dei dispositivi che conoscono la chiave di accesso | Leggere schermo, audio, file, chat, comandi |
| Inoltra i messaggi di avvio connessione, firmati dai dispositivi | Modificarli senza essere scoperto (firme end-to-end) |
| Risponde alle richieste STUN e inoltra, se serve, pacchetti già cifrati (TURN) | Decifrare il traffico inoltrato |

Il server vede ID, chiavi pubbliche, indirizzi IP, orari e dimensioni del traffico inoltrato.

## Avvio

```powershell
.\FeliDeskServer.exe --public-ip 203.0.113.7
```

Al primo avvio crea una chiave casuale in `server.key` (nella cartella corrente) e stampa il link di
invito da incollare in FeliDesk.

| Opzione | Significato | Predefinito |
|---|---|---|
| `--port N` | porta TCP di segnalazione e porta UDP STUN/TURN | 21116 |
| `--key TESTO` | chiave di accesso (resta visibile nell'elenco processi: preferire il file) | – |
| `--key-file PERCORSO` | file della chiave | `server.key` |
| `--public-ip INDIRIZZO` | indirizzo pubblico annunciato per il relay (dietro NAT) | – |
| `--relay-ports A-B` | porte UDP per il traffico inoltrato | 49160-49200 |
| `--no-relay` | solo segnalazione, niente STUN/TURN | – |
| `--cert FILE --cert-key FILE` | abilita `wss://` con certificato PEM | – |
| `--bind INDIRIZZO` | ascolta solo su quell'indirizzo | tutti (IPv4 e IPv6) |

## Porte da aprire (firewall e router)

- TCP `21116`
- UDP `21116`
- UDP `49160-49200` (solo con relay)

Regole per Windows Defender Firewall (PowerShell come amministratore):

```powershell
New-NetFirewallRule -DisplayName "FeliDesk Server TCP" -Direction Inbound -Action Allow -Protocol TCP -LocalPort 21116
```

```powershell
New-NetFirewallRule -DisplayName "FeliDesk Server UDP" -Direction Inbound -Action Allow -Protocol UDP -LocalPort 21116,49160-49200
```

## Avvio automatico

Pianifica il programma con l'Utilità di pianificazione ("All'avvio del computer"), impostando come
cartella di lavoro quella che contiene `server.key`.

## Limiti di protezione integrati

256 dispositivi, 16 connessioni per indirizzo IP, blocco temporaneo dopo 10 registrazioni errate al
minuto, limite di frequenza dei messaggi, messaggi di 64 KB al massimo, credenziali relay temporanee
(24 ore) diverse per ogni dispositivo.

## Limitazioni

- Il server è compilato **solo per Windows**: non esiste una versione Linux.
- Il relay è **solo UDP** (niente TURN su TCP o TLS).
- Un client registrato può usare il relay verso qualunque indirizzo raggiungibile dal server, rete
  locale compresa: condividi la chiave solo con persone fidate e cambiala se trapela (elimina
  `server.key` e riavvia).
- Con `ws://` (predefinito) chi osserva la rete vede ID e indirizzi IP scambiati durante l'avvio; il
  contenuto delle sessioni resta cifrato. `wss://` cifra anche questa fase, ma FeliDesk **non
  verifica il certificato** del server: l'autenticità dei computer è garantita dalle firme
  end-to-end, non dal certificato.
- In alternativa al relay integrato puoi usare un server TURN esterno (per esempio coturn),
  inserendo `host:porta`, utente e password in *Impostazioni › Rete* su entrambi i PC.
