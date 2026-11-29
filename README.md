# FeliDesk

Software personale di controllo remoto per Windows 10/11 a 64 bit, scritto in C++20 con codice
originale: WebRTC (ICE/STUN/TURN, DTLS), cattura DXGI, codifica H.264/H.265 hardware tramite Media
Foundation, audio Opus, interfaccia Direct2D, italiano e inglese.

- Uso: [docs/GUIDA.md](docs/GUIDA.md)
- Server: [docs/SERVER.md](docs/SERVER.md)
- Sicurezza: [docs/SICUREZZA.md](docs/SICUREZZA.md)
- Test e prestazioni: [docs/RAPPORTO_TEST.md](docs/RAPPORTO_TEST.md)
- Licenze di terze parti: [licenses/THIRD_PARTY.md](licenses/THIRD_PARTY.md)

## Compilare

Servono Visual Studio Build Tools 2022 (C++ x64, con CMake e Ninja inclusi), Windows SDK 10/11 e Git.
Python con Pillow serve solo per rigenerare le icone dai disegni SVG in `resources/logo`
(`python scripts/make_icon.py`, verifica con `--check`).

```powershell
.\scripts\fetch-deps.ps1
```

```powershell
.\scripts\build.ps1
```

```powershell
.\build\Release\bin\felidesk_tests.exe
```

```powershell
.\scripts\package.ps1
```

I pacchetti finiscono in `dist\`.

## Struttura

| Cartella | Contenuto |
|---|---|
| `src/core` | utilità, impostazioni, registro, immagini |
| `src/crypto` | identità, firme, DPAPI, J-PAKE |
| `src/net` | segnalazione, server, connessione WebRTC |
| `src/session` | motore, sessioni in entrata e in uscita, protocollo |
| `src/video` | cattura, conversione GPU, codifica, decodifica |
| `src/audio` | WASAPI e Opus |
| `src/input` | mouse, tastiera, appunti |
| `src/files` | trasferimento file |
| `src/ui` | interfaccia Direct2D |
| `src/app`, `server`, `installer`, `tests` | programmi eseguibili |

Il motore (`fd_core`) non dipende dall'interfaccia ed è provato dai test senza finestre.

### Architettura di una sessione

```
Controllo (viewer)                 Server di rendezvous                Controllato (host)
      |  messaggi firmati  ------------>  inoltro  ------------>  verifica firma, richiesta
      |<=================== WebRTC cifrato (diretto, o relay TURN) ===================>|
      |  canali: control · video · audio · input · file                                |
```

## Opzioni da riga di comando

`FeliDesk.exe --data-dir <cartella>` usa un profilo separato (utile per prove con due istanze).
`--minimized` avvia nell'area di notifica.
