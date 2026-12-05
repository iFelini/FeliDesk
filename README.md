<p align="center">
  <img src="resources/logo/felidesk.svg" alt="FeliDesk logo" width="140">
</p>

<h1 align="center">FeliDesk</h1>

<p align="center">
  Remote desktop for Windows, made for helping a friend: see and control each other's PC,<br>
  with sound, files and chat, over an end-to-end encrypted connection.
</p>

<p align="center">
  Windows 10/11 x64 · Linux x86_64 (preview) · C++20 · English and Italian
</p>

<p align="center">
  Nicholas Ardito · Maxim Cognigni
</p>

<p align="center">
  <img src="docs/images/home.png" alt="FeliDesk home: your ID and temporary code, connecting to another computer, saved computers" width="860">
</p>

## Features

**Screen and sound**
- Hardware H.264 / H.265 video up to 144 fps, with DXGI capture and a GDI fallback.
- Adapts to the line: only a few frames are kept in flight, so a slow connection costs sharpness
  and frame rate rather than seconds of delay.
- Remote audio with a volume mixer for each application.
- Monitor selection, full screen, screenshots and live statistics.

**Control**
- Mouse and keyboard, with an automatic mode for different keyboard layouts.
- The owner of the controlled PC always comes first: while they use the mouse, the remote one waits.
- Two distinct pointers, each in its own colour, named after the computer using it.
- Toolbar and session panel can be dragged, snap to the edges and fold into a small pill.

**Files and chat**
- File transfer in both directions, with integrity checks.
- A shared folder that exposes only what is inside it.
- Chat with attachments and picture previews, and optional clipboard sharing.

**Connecting**
- 9-digit ID, temporary code, or unattended password.
- Trusted devices and a saved computer list.
- Self-hosted rendezvous server, built into the app or standalone, with STUN/TURN relay.
- IPv4 and IPv6, invite links, signed in-app updates. No FeliDesk account, no ads.

## Screenshots

<table>
  <tr>
    <td align="center" valign="top" width="50%">
      <img src="docs/images/request.png" alt="Connection request with verification code and permissions" width="380"><br>
      <sub>Every request shows a verification code and what will be allowed</sub>
    </td>
    <td align="center" valign="top" width="50%">
      <img src="docs/images/permissions.png" alt="Session panel with permissions" width="420"><br>
      <sub>Permissions can be changed at any moment during a session</sub><br><br>
      <img src="docs/images/chat.png" alt="Session panel with chat" width="420"><br>
      <sub>Chat from the session panel</sub><br><br>
      <img src="docs/images/island-small.png" alt="Folded session panel" width="164"><br>
      <sub>The panel folded: still visible, out of the way</sub>
    </td>
  </tr>
</table>

<p align="center">
  <img src="docs/images/devices.png" alt="Saved devices" width="860"><br>
  <sub>Saved computers and the devices authorised for access without approval</sub>
</p>

<p align="center">
  <img src="docs/images/security.png" alt="Security settings" width="860"><br>
  <sub>Security settings and default permissions</sub>
</p>

<sub>The screenshots show the application's own windows with made-up names and throwaway IDs.</sub>

## Security

- Screen, audio, input, files and chat travel over encrypted WebRTC data channels (DTLS),
  directly between the two computers or through a relay that cannot read them.
- Signalling messages are signed by each device. Codes and passwords are proven with J-PAKE,
  so they are never sent, and both sides can compare a 6-digit verification code.
- Separate permissions for screen, input, audio, files, shared folder and clipboard.
- A session indicator is always visible on the controlled computer, and **Ctrl+Alt+F12** ends the
  session at once. There is no hidden mode and Windows protections are not bypassed.
- Updates are accepted only if signed with the publisher's key and newer than the installed version.

The project has **not been independently audited**. Details (in Italian):
[docs/SICUREZZA.md](docs/SICUREZZA.md).

## Getting started

1. Download `FeliDesk-Setup-<version>.exe` from the repository's **Releases** page on both
   computers. A portable `.zip` is produced by the packaging script. The program has no commercial
   code-signing certificate, so Windows SmartScreen may warn you.
2. On one computer choose **Host on this PC** and send the invite to your friend, who pastes it into
   FeliDesk. The invite contains the server key: share it privately.
3. To connect from the Internet, forward on the router of the hosting PC **TCP 21116**,
   **UDP 21116** and **UDP 49160–49200**. Behind carrier-grade NAT this is not possible: use IPv6,
   a VPN or a server reachable by both.
4. Type the other computer's ID, choose how to authenticate and accept the request on the other side.

A standalone server is also available:

```powershell
.\FeliDeskServer.exe --public-ip 203.0.113.7
```

## Linux (preview)

The same program, with the same window, runs on Linux x86_64 and connects to and from Windows.
Being controlled works on X11 and, on Wayland, on compositors with the wlroots protocols (tried on
Sway and niri, not on Hyprland); GNOME and KDE on Wayland can control others but not be controlled.
Video is encoded on NVIDIA cards when present, otherwise in software. The AppImage installs itself
at its first start and updates from the releases (signed files); the archive does not. It has been
tried in virtual machines and on screenless desktops, not yet on a physical Linux PC. Downloads are
the Linux pre-releases on the **Releases** page; build and test notes (in Italian) are in
[docs/LINUX.md](docs/LINUX.md) and [docs/LEGGIMI-LINUX.txt](docs/LEGGIMI-LINUX.txt).

## Limitations

- The rest of this page is about Windows, x64. Developed and tested on Windows 11; Windows 10
  (1809 or later) is the target but has not been tested.
- The UAC prompt, the lock screen and Ctrl+Alt+Del are not accessible, and windows running as
  administrator do not receive remote input.
- One incoming session at a time, up to four outgoing.

## Building

Requirements: Visual Studio Build Tools 2022 (C++ x64, including CMake and Ninja), Windows 10/11
SDK and Git. Python with Pillow is only needed to regenerate the icons from the SVG drawings in
`resources/logo` (`python scripts/make_icon.py`, verify with `--check`).

```powershell
.\scripts\fetch-deps.ps1
```

```powershell
.\scripts\build.ps1
```

```powershell
.\build\Release\bin\felidesk_tests.exe
```

The tests open a window with moving shapes in the top left corner for the video checks; `--quiet`
hides it. `--filter congestion --net` measures delay over simulated narrow lines.

```powershell
.\scripts\package.ps1
```

Packages are written to `dist\`.

## Project layout

| Folder | Content |
|---|---|
| `src/core` | utilities, settings, log, images |
| `src/crypto` | identity, signatures, DPAPI, J-PAKE |
| `src/net` | signalling, rendezvous server, WebRTC connection |
| `src/session` | engine, incoming and outgoing sessions, protocol |
| `src/video` | capture, GPU conversion, encoding, decoding, rate control |
| `src/audio` | WASAPI and Opus |
| `src/input` | mouse, keyboard, clipboard |
| `src/files` | file transfer and shared folder |
| `src/update` | signed updates from GitHub releases |
| `src/ui` | Direct2D interface |
| `src/app`, `server`, `installer`, `tools`, `tests` | executables |

The engine (`fd_core`) does not depend on the interface and is tested without windows.

```
Viewer                              Rendezvous server                          Controlled PC
  |  signed messages  ------------------>  relayed  ------------------>  signature check, request
  |<====================== encrypted WebRTC (direct, or TURN relay) ===========================>|
  |  channels: control · video · audio · input · file · motion                                  |
```

## Command line

`FeliDesk.exe --data-dir <folder>` uses a separate profile (handy to test two instances).
`--minimized` starts in the notification area.

## Documentation

The detailed documents are in Italian: [user guide](docs/GUIDA.md), [server](docs/SERVER.md),
[security](docs/SICUREZZA.md), [updates](docs/AGGIORNAMENTI.md),
[test report](docs/RAPPORTO_TEST.md). Third-party components and their licences are listed in
[licenses/THIRD_PARTY.md](licenses/THIRD_PARTY.md).
