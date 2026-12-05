# Librerie e risorse di terze parti

FeliDesk usa esclusivamente le componenti seguenti, **non modificate**, scaricate dalle fonti
ufficiali con `scripts/fetch-deps.ps1`. I testi completi delle licenze sono in questa cartella.

| Componente | Versione | Uso | Licenza | Sorgenti |
|---|---|---|---|---|
| libdatachannel | 0.24.9 | WebRTC (data channel), WebSocket | MPL-2.0 | https://github.com/paullouisageneau/libdatachannel |
| libjuice | 1.7.6 | ICE, STUN, TURN (client e server) | MPL-2.0 | https://github.com/paullouisageneau/libjuice |
| usrsctp | commit 6a768c4 | trasporto SCTP | BSD-3-Clause | https://github.com/sctplab/usrsctp |
| plog | commit 94899e0 | registro interno di libdatachannel | MIT | https://github.com/SergiusTheBest/plog |
| Mbed TLS | 3.6.8 | TLS/DTLS, EC J-PAKE | Apache-2.0 (a scelta GPL-2.0+) | https://github.com/Mbed-TLS/mbedtls |
| Opus | 1.5.2 | codec audio | BSD-3-Clause | https://github.com/xiph/opus |
| JSON for Modern C++ | 3.12.0 | formato dei messaggi e delle impostazioni | MIT | https://github.com/nlohmann/json |
| Outfit (font) | commit 9027738 | tipografia dell'interfaccia | SIL OFL 1.1 | https://github.com/Outfitio/Outfit-Fonts |

Per la licenza MPL-2.0 il codice sorgente dei file coperti è disponibile agli indirizzi indicati
sopra (libdatachannel al commit `bdd115e4f8f303591cb8d1932efed4375036a112`, libjuice al commit
`9924b454794e00237192c799b7d07d9c7b00af2e`). FeliDesk modifica due file di libjuice (`juice.h` e
`server.c`, per decidere verso quali indirizzi il relè può inoltrare): le modifiche, con la stessa
licenza, sono in `patches/libjuice-peer-filter.patch` nel repository
https://github.com/maxim-cognigni/FeliDesk.

## Solo per compilare la versione Linux

Per la codifica sulle schede NVIDIA si usano le intestazioni di **nv-codec-headers** (ffnvcodec, licenza MIT,
https://git.videolan.org/?p=ffmpeg/nv-codec-headers.git), prese dalla distribuzione. Le librerie di NVIDIA non
sono distribuite: sono quelle del driver installato.

## Componenti di Windows

Cattura (DXGI Desktop Duplication, GDI), codifica e decodifica H.264/H.265 (Media Foundation e
codificatori forniti dai driver NVIDIA, AMD o Intel), audio (WASAPI), crittografia (CNG, DPAPI),
grafica (Direct3D 11, Direct2D, DirectWrite), notifiche (Windows Runtime) e immagini (WIC) sono quelli del sistema operativo:
FeliDesk non distribuisce codec video e non richiede licenze di codec proprie.

## Componenti di Linux

Le descrizioni dei protocolli Wayland in `protocols/` (wlr-screencopy e wlr-virtual-pointer del progetto
wlr-protocols; virtual-keyboard di wlroots) sono di Simon Ser, Andri Yngvason, Josef Gajdusek, Purism e altri,
con licenza MIT: il testo è in testa a ciascun file. Si usano anche libwayland e libxkbcommon del sistema (MIT).

La versione per Linux usa inoltre, dalle librerie installate nel sistema e **non distribuite** con
FeliDesk: OpenH264 (video H.264, BSD-2-Clause), Cairo (LGPL-2.1 o MPL-1.1), FreeType (FTL o GPL-2.0),
le librerie di X11 (MIT), il client di PulseAudio (LGPL-2.1+) e GLib (LGPL-2.1+). Le componenti della
tabella sopra sono invece incluse nei programmi, anche su Linux (le scarica `scripts/fetch-deps.sh`).

## Font del design di riferimento

Il riferimento grafico usa il font commerciale *Lufga*, che non è incluso: FeliDesk usa *Outfit*,
dalle forme affini e con licenza libera. Icone e logo di FeliDesk sono disegni originali.
