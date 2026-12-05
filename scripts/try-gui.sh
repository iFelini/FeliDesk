#!/bin/sh
# Tries the window of the program on one computer with two virtual screens (needs Xvfb): the computer that
# is controlled is :77, the one that controls it is :78. A hand (felidesk_guicheck) clicks and types
# like a person would; what is checked is what the windows show.
#
#   sh try-gui.sh /path/to/bin       (the folder with felidesk, felidesk_guicheck, felidesk_xprobe)
#   SHOTS=/some/dir sh try-gui.sh .. keeps a picture of each step there
#   FD_COMPOSITED=1 sh try-gui.sh .. says that the controlled screen is composed: the rounded windows are
#                                    then transparent in their corners
set -u
BIN=${1:?path to the folder with the programs}
FELIDESK=$BIN/felidesk
G=$BIN/felidesk_guicheck
XPROBE=$BIN/felidesk_xprobe
WORK=$(mktemp -d /tmp/felidesk-gui.XXXXXX)
PORT=22100
FAILS=0
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; pkill -P $$ 2>/dev/null; kill $(jobs -p) 2>/dev/null; }
trap cleanup EXIT
ok() { echo "[ OK ] $1"; }
bad() { echo "[FAIL] $1"; FAILS=$((FAILS + 1)); }
shot() { [ -n "${SHOTS:-}" ] && DISPLAY=$1 "$G" shot "$SHOTS/$2.png" 2>/dev/null; return 0; }
export LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8   # the texts the clicks below are measured on

Xvfb :77 -screen 0 1280x800x24 -nolisten tcp > "$WORK/xvfb77.log" 2>&1 & PIDS="$PIDS $!"
Xvfb :78 -screen 0 1280x800x24 -nolisten tcp > "$WORK/xvfb78.log" 2>&1 & PIDS="$PIDS $!"
sleep 2
# FD_WM=1: a window manager on both screens, as on a desktop (windows are shown a moment after they ask)
if [ -n "${FD_WM:-}" ]; then
  DISPLAY=:77 "$G" wm 200 > "$WORK/wm77.log" 2>&1 & PIDS="$PIDS $!"
  DISPLAY=:78 "$G" wm 200 > "$WORK/wm78.log" 2>&1 & PIDS="$PIDS $!"
  sleep 0.5
fi
DISPLAY=:77 "$XPROBE" paint 2060C0 120 > "$WORK/host-screen.log" 2>&1 & PIDS="$PIDS $!"
if [ -n "${FD_COMPOSITED:-}" ]; then
  DISPLAY=:77 "$G" compositor 200 > "$WORK/compositor.log" 2>&1 & PIDS="$PIDS $!"
  sleep 0.5
fi

"$FELIDESK" server --data "$WORK/server" --port $PORT > "$WORK/server.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
INVITE=$(sed -n 's/.*invito: \(felidesk:\/\/[^ ]*\)/\1/p' "$WORK/server.log" | head -1)
[ -n "$INVITE" ] || { echo "no invite link in the server output"; cat "$WORK/server.log"; exit 1; }
LINK="felidesk://127.0.0.1:$PORT/#${INVITE##*#}"
# each computer has a home of its own, so that what is received can be looked for
mkdir -p "$WORK/home-host" "$WORK/home-viewer" "$WORK/mine/una cartella"
printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhWmMIQAAAABJRU5ErkJggg==' | base64 -d > "$WORK/mine/dal visualizzatore.png"
cp "$WORK/mine/dal visualizzatore.png" "$WORK/mine/dal computer.png"
echo "contenuto del primo" > "$WORK/mine/prova perche' si' 100% à.txt"
echo "dentro la cartella" > "$WORK/mine/una cartella/dentro.txt"
arrived() { # arrived HOME NAME SECONDS: a file of that name appears below that home
  i=0; while [ $i -lt "$3" ]; do [ -n "$(find "$1" -name "$2" -size +0c 2>/dev/null | head -1)" ] && return 0; sleep 1; i=$((i + 1)); done; return 1
}

HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" --invite "$LINK" --name "Host GUI" > /dev/null
HOME="$WORK/home-viewer" "$FELIDESK" config --data "$WORK/viewer" --invite "$LINK" --name "Viewer GUI" > /dev/null
HID=$(HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" | sed -n 's/^ID: *//p' | tr -d ' ')

# --- the two windows open and are drawn
HOME="$WORK/home-host" DISPLAY=:77 "$FELIDESK" --data "$WORK/host" > "$WORK/host.log" 2>&1 & PIDS="$PIDS $!"
# with a sound server of two outputs (FD_SINKS="a b", see test-linux.sh) the shared computer plays on the
# first and the viewer on the second, so that what arrives can be measured there
SINK_A=""; SINK_B=""
if [ -n "${FD_SINKS:-}" ] && [ -x "$BIN/felidesk_audiocheck" ] && command -v pacat >/dev/null 2>&1; then
  set -- $FD_SINKS; SINK_A=$1; SINK_B=$2
  pactl set-default-sink "$SINK_A"
fi
if [ -n "$SINK_B" ]; then
  HOME="$WORK/home-viewer" PULSE_SINK=$SINK_B DISPLAY=:78 "$FELIDESK" --data "$WORK/viewer" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
else
  HOME="$WORK/home-viewer" DISPLAY=:78 "$FELIDESK" --data "$WORK/viewer" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
fi
DISPLAY=:77 "$G" wait "FeliDesk" 10 > /dev/null && ok "the window of the controlled computer opens" || bad "the window of the controlled computer opens"
DISPLAY=:78 "$G" wait "FeliDesk" 10 > /dev/null && ok "the window of the other computer opens" || bad "the window of the other computer opens"
sleep 3
COLORS=$(DISPLAY=:78 "$G" colors "FeliDesk")
[ "${COLORS:-0}" -gt 2000 ] && ok "the window is drawn ($COLORS colours)" || bad "the window is drawn (${COLORS:-0} colours)"
# the first start shows what is new: it is closed like a person would
DISPLAY=:77 "$G" click 861 673
DISPLAY=:78 "$G" click 861 673
sleep 1
shot :78 gui-1-home

# --- the ID is typed into the field and Connect is pressed
DISPLAY=:78 "$G" click 340 552
sleep 0.5
DISPLAY=:78 "$G" type "$HID"
sleep 0.5
shot :78 gui-2-typed
DISPLAY=:78 "$G" click 620 552

# --- the controlled computer sees the request
if DISPLAY=:77 "$G" wait "Connection request — FeliDesk" 15 > /dev/null; then ok "the request window opens on the controlled computer"; else bad "the request window opens on the controlled computer"; fi
sleep 1
shot :77 gui-3-request
# a window of one size, which desktops that arrange windows by themselves leave floating
floats() { # floats TITLE WHAT
  F=$(DISPLAY=:77 "$G" floats "$1"); echo "    $2: $F"
  if echo "$F" | awk '{ exit !($2 == $4 && $2 == $6 && $NF == "floating") }' && [ -n "$F" ]; then
    ok "$2 is a floating window of one size"
  else
    bad "$2 is a floating window of one size"
  fi
}
floats "Connection request — FeliDesk" "the request window"
# on a composed screen the corners of the rounded windows hold nothing, also for a compositor that does not
# look at the shape of windows: their picture itself is transparent there
corners() { # corners TITLE WHAT NAME
  [ -n "${FD_COMPOSITED:-}" ] || return 0
  C=$(DISPLAY=:77 "$G" corners "$1" ${SHOTS:+"$SHOTS/$3.png"}); echo "    $2: $C"
  echo "$C" | awk '{ exit !($2 == 32 && $4 == 0 && $5 == 0 && $6 == 0 && $7 == 0 && $9 > 200 && $11 > 200) }' &&
    ok "$2: nothing in its corners" || bad "$2: nothing in its corners"
}
corners "Connection request — FeliDesk" "the request window" corners-request
DISPLAY=:78 "$G" wait "FeliDesk — connection" 3 > /dev/null && ok "the other computer shows its waiting window" || bad "the other computer shows its waiting window"
# the access to the files starts off: the person here turns it on for this session
ON="49 123 255 14"
BEFORE=$(DISPLAY=:77 "$G" count "Connection request — FeliDesk" $ON)
DISPLAY=:77 "$G" click 835 469   # File system access
sleep 1
AFTER=$(DISPLAY=:77 "$G" count "Connection request — FeliDesk" $ON)
echo "    blue of the switches before and after turning on the file access: $BEFORE $AFTER"
[ "${AFTER:-0}" -gt $((${BEFORE:-0} + 300)) ] && ok "the access to the files starts off and can be turned on" || bad "the access to the files starts off and can be turned on"
# so does the audio: turned on here for the checks of the sound further down
BEFORE=$(DISPLAY=:77 "$G" count "Connection request — FeliDesk" $ON)
DISPLAY=:77 "$G" click 835 433   # Hear audio
sleep 1
AFTER=$(DISPLAY=:77 "$G" count "Connection request — FeliDesk" $ON)
echo "    blue of the switches before and after turning on the audio: $BEFORE $AFTER"
[ "${AFTER:-0}" -gt $((${BEFORE:-0} + 300)) ] && ok "the audio starts off and can be turned on" || bad "the audio starts off and can be turned on"
DISPLAY=:77 "$G" click 756 666   # Accept

# --- the session
if DISPLAY=:78 "$G" wait "FeliDesk — Host GUI" 20 > /dev/null; then ok "the session window opens on the viewer"; else bad "the session window opens on the viewer"; fi
if DISPLAY=:77 "$G" wait "Remote session active — FeliDesk" 10 > /dev/null; then ok "the indicator is shown on the controlled computer"; else bad "the indicator is shown on the controlled computer"; fi
floats "Remote session active — FeliDesk" "the island as it opens"
corners "Remote session active — FeliDesk" "the island" corners-island
sleep 4
shot :78 gui-4-session
shot :77 gui-4-host
# the part of the shared screen that is the colour painted by the probe (left of the program's window)
PIXEL=$(DISPLAY=:78 "$G" pixel 96 400)
echo "    pixel of the viewer over the shared screen: $PIXEL (shared screen 32 96 192)"
set -- $PIXEL
near() { [ "$1" -ge $(($2 - 12)) ] && [ "$1" -le $(($2 + 12)) ]; }
if near "${1:-0}" 32 && near "${2:-0}" 96 && near "${3:-0}" 192; then ok "the session window shows the other screen"; else bad "the session window shows the other screen"; fi
DISPLAY=:78 "$G" click 96 400
sleep 1
grep -q "button 1" "$WORK/host-screen.log" && ok "a click in the session window arrives on the other screen" || bad "a click in the session window arrives on the other screen"
DISPLAY=:78 "$G" type "a"
sleep 1
grep -q "key 97" "$WORK/host-screen.log" && ok "a key typed in the session window arrives" || bad "a key typed in the session window arrives"

# --- once the pointer of the viewer rests, its name stands beside it on the controlled computer; the mouse
# goes through it
sleep 3
TAG=$(DISPLAY=:77 "$G" count "FeliDesk pointer" 47 123 255 24 2>/dev/null)
shot :77 gui-4b-pointer
echo "    blue pixels of the name beside the pointer: ${TAG:-none}"
[ "${TAG:-0}" -gt 300 ] && ok "the name of who controls stands beside the resting pointer" || bad "the name of who controls stands beside the resting pointer"

# --- the mixer: two programs play on the shared computer, one is muted from the viewer's toolbar
if [ -n "$SINK_A" ]; then
  "$BIN/felidesk_audiocheck" --tone "$WORK/a.raw" 440
  "$BIN/felidesk_audiocheck" --tone "$WORK/b.raw" 1000
  for t in a:tonea:ToneA b:toneb:ToneB; do
    set -- $(echo $t | tr ':' ' ')
    PULSE_PROP="application.process.binary=$2" pacat --playback --format=float32le --rate=48000 --channels=2 \
      --client-name="$3" --device="$SINK_A" "$WORK/$1.raw" & PIDS="$PIDS $!"
  done
  sleep 3
  set -- $("$BIN/felidesk_audiocheck" --measure "$SINK_B.monitor"); A1=${1:-0}; B1=${2:-0}
  echo "    heard on the viewer's side before the mix (440 Hz, 1000 Hz, thousandths): $A1 $B1"
  [ "$A1" -gt 100 ] && [ "$B1" -gt 100 ] && ok "the sound of the shared computer arrives" || bad "the sound of the shared computer arrives"
  DISPLAY=:78 "$G" click 479 76      # the Volume button of the toolbar
  sleep 1
  DISPLAY=:78 "$G" click 640 228     # Application mixer
  sleep 3
  shot :78 gui-5a-mixer
  # the list, by name: FeliDesk (the viewer's own player: only here, both computers being one), ToneA, ToneB.
  # The first is muted so that what is played here does not come back, then ToneB
  DISPLAY=:78 "$G" click 481 294
  sleep 1
  DISPLAY=:78 "$G" click 481 418
  sleep 3
  shot :78 gui-5b-muted
  set -- $("$BIN/felidesk_audiocheck" --measure "$SINK_B.monitor"); A2=${1:-0}; B2=${2:-0}
  echo "    heard after muting one application: $A2 $B2"
  [ "$A2" -gt 200 ] && [ "$B2" -lt 30 ] && ok "an application muted from the viewer is not heard, the other is" || bad "an application muted from the viewer is not heard, the other is"
  DISPLAY=:78 "$G" click 479 76      # the choices closed again
  sleep 1
fi

# --- the chat: opened on the indicator of the controlled computer, then a line written in the viewer
DISPLAY=:77 "$G" click 713 40
sleep 1
HEIGHT=$(DISPLAY=:77 "$G" windows | awk '/Remote session active/ { split($2, a, /[x+]/); print a[2] }')
[ "${HEIGHT:-0}" -gt 100 ] && ok "the chat panel opens on the indicator" || bad "the chat panel opens on the indicator (height ${HEIGHT:-?})"
floats "Remote session active — FeliDesk" "the island with the chat open"
corners "Remote session active — FeliDesk" "the island with the chat open" corners-chat
BLUE="46 123 255 14"   # the colour of the bubble of a line of one's own
HOSTBLUE=$(DISPLAY=:77 "$G" count "Remote session active — FeliDesk" $BLUE)
SPOT=$(DISPLAY=:77 "$G" pixel 378 96)   # where a line of the other side appears, on the left
MINE=$(DISPLAY=:78 "$G" count "FeliDesk — Host GUI" $BLUE)
DISPLAY=:78 "$G" click 576 76     # the Chat button of the toolbar
sleep 1
DISPLAY=:78 "$G" type "ciao"
DISPLAY=:78 "$G" key Return
sleep 2
shot :78 gui-5-chat
shot :77 gui-6-host-chat
MINE2=$(DISPLAY=:78 "$G" count "FeliDesk — Host GUI" $BLUE)
HOSTBLUE2=$(DISPLAY=:77 "$G" count "Remote session active — FeliDesk" $BLUE)
SPOT2=$(DISPLAY=:77 "$G" pixel 378 96)
differ() { set -- $1 $2; d=0; for p in "$(($1 - $4))" "$(($2 - $5))" "$(($3 - $6))"; do d=$((d + ${p#-})); done; [ $d -gt 25 ]; }
echo "    viewer's own blue pixels: $MINE -> $MINE2; controlled computer's: $HOSTBLUE -> $HOSTBLUE2; spot: $SPOT -> $SPOT2"
[ "${MINE2:-0}" -gt $((${MINE:-0} + 300)) ] && ok "a line written in the viewer's chat is written there" || bad "a line written in the viewer's chat is written there"
differ "$SPOT" "$SPOT2" && ok "it shows in the chat of the controlled computer" || bad "it shows in the chat of the controlled computer"
# the keys of the chat stay here: typed over there they would make a line of that computer's own
[ "${HOSTBLUE2:-0}" -lt $((${HOSTBLUE:-0} + 300)) ] && ok "typing in the chat does not type on the other computer" || bad "typing in the chat does not type on the other computer"

# --- files dragged into the windows, as from a file manager
# onto the session window with its chat open: an attachment (a picture needs no consent)
R=$(DISPLAY=:78 "$G" drop "FeliDesk — Host GUI" "$WORK/mine/dal visualizzatore.png"); echo "    drop on the viewer's chat: $R"
arrived "$WORK/home-host" "dal visualizzatore.png" 10 && ok "a picture dropped on the viewer's chat arrives" || bad "a picture dropped on the viewer's chat arrives"
# onto the island with its chat open: an attachment for the other side
R=$(DISPLAY=:77 "$G" drop "Remote session active — FeliDesk" "$WORK/mine/dal computer.png"); echo "    drop on the island's chat: $R"
arrived "$WORK/home-viewer" "dal computer.png" 10 && ok "a picture dropped on the island's chat arrives" || bad "a picture dropped on the island's chat arrives"
# onto the session window without the chat: files and folders go to the other computer
DISPLAY=:78 "$G" click 1199 71     # the panel closed
sleep 1
R=$(DISPLAY=:78 "$G" drop "FeliDesk — Host GUI" "uri:http://example.invalid/x" "uri:file://another-host/etc/hostname"); echo "    drop of addresses that are not files of this computer: $R"
case "$R" in refused*) ok "addresses that are not files of this computer are not taken" ;; *) bad "addresses that are not files of this computer are not taken" ;; esac
R=$(DISPLAY=:78 "$G" drop "FeliDesk — Host GUI" "$WORK/mine/prova perche' si' 100% à.txt" "$WORK/mine/una cartella"); echo "    drop of a file and a folder: $R"
arrived "$WORK/home-host" "prova perche' si' 100% à.txt" 15 && arrived "$WORK/home-host" "dentro.txt" 15 && ok "a file (with spaces and accents) and a folder dropped on the viewer arrive" || bad "a file (with spaces and accents) and a folder dropped on the viewer arrive"
shot :78 gui-6b-dropped

# --- the person at the controlled computer ends the session with the button of the indicator
DISPLAY=:77 "$G" click 713 40   # chat closed again
sleep 1
# the island reduced, and opened again: floating, and round, in both sizes
island() { DISPLAY=:77 "$G" windows | awk '/Remote session active/ { split($2, a, /[x+]/); print a[1], a[2], a[3], a[4] }'; }
set -- $(island)
DISPLAY=:77 "$G" own-click $(($3 + 439)) $(($4 + 30))   # Collapse: for the person here only
sleep 1
set -- $(island)
shot :77 gui-6c-reduced
[ "${1:-0}x${2:-0}" = 164x40 ] && ok "the island is reduced" || bad "the island is reduced (${1:-?}x${2:-?})"
floats "Remote session active — FeliDesk" "the island reduced"
corners "Remote session active — FeliDesk" "the island reduced" corners-pill
DISPLAY=:77 "$G" own-click $(($3 + 144)) $(($4 + 20))   # opened again
sleep 1
set -- $(island)
[ "${1:-0}x${2:-0}" = 580x60 ] && ok "and opened again" || bad "and opened again (${1:-?}x${2:-?})"
if [ -n "${FD_WM:-}" ]; then
  DISPLAY=:77 "$G" key ctrl+alt+End   # the keys that end a session from anywhere
else
  DISPLAY=:77 "$G" click 866 38       # Disconnect
fi
GONE=0
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
  DISPLAY=:77 "$G" windows | grep -q "Remote session active" || { GONE=1; break; }
  sleep 1
done
[ "$GONE" = 1 ] && ok "the indicator goes away when the session ends" || bad "the indicator goes away when the session ends"
shot :78 gui-7-ended

echo
echo "failures: $FAILS   (logs in $WORK)"
cp "$WORK"/*.log /tmp/ 2>/dev/null
exit $FAILS
