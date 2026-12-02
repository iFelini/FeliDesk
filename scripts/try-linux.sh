#!/bin/sh
# Tries the program on one computer with two virtual screens (needs Xvfb): the screen :77 is the one
# that is shared, a window of the viewer on :78 shows it, and what is done there is done on :77.
#
#   sh try-linux.sh /path/to/felidesk /path/to/felidesk_xprobe
set -u
FELIDESK=${1:?path to felidesk}
XPROBE=${2:?path to felidesk_xprobe}
WORK=$(mktemp -d /tmp/felidesk-try.XXXXXX)
PORT=22000
FAILS=0
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; pkill -P $$ 2>/dev/null; kill $(jobs -p) 2>/dev/null; }
trap cleanup EXIT
ok() { echo "[ OK ] $1"; }
bad() { echo "[FAIL] $1"; FAILS=$((FAILS + 1)); }
start() { "$@" & PIDS="$PIDS $!"; }

Xvfb :77 -screen 0 1280x720x24 -nolisten tcp > "$WORK/xvfb77.log" 2>&1 & PIDS="$PIDS $!"
Xvfb :78 -screen 0 1280x720x24 -nolisten tcp > "$WORK/xvfb78.log" 2>&1 & PIDS="$PIDS $!"
sleep 2

# the screen that is shared: a colour, and a window that says what arrives on it
DISPLAY=:77 "$XPROBE" paint 2060C0 120 > "$WORK/host-screen.log" 2>&1 & PIDS="$PIDS $!"

# the rendezvous server
"$FELIDESK" server --data "$WORK/server" --port $PORT > "$WORK/server.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
INVITE=$(sed -n 's/.*invito: \(felidesk:\/\/[^ ]*\)/\1/p' "$WORK/server.log" | head -1)
[ -n "$INVITE" ] || { echo "no invite link in the server output"; cat "$WORK/server.log"; exit 1; }
KEY=${INVITE##*#}
LINK="felidesk://127.0.0.1:$PORT/#$KEY"

# the host: answers "c" (full control) to the first request
( sleep 6; echo c; sleep 100 ) | DISPLAY=:77 "$FELIDESK" host --data "$WORK/host" --invite "$LINK" --name "Host di prova" > "$WORK/host.log" 2>&1 & PIDS="$PIDS $!"
sleep 4
ID=$(sed -n 's/^  ID: *\([0-9 ]*\)$/\1/p' "$WORK/host.log" | head -1 | tr -d ' ')
CODE=$(sed -n 's/^  Codice: *\([A-Z0-9]*\).*/\1/p' "$WORK/host.log" | head -1)
[ -n "$ID" ] && [ -n "$CODE" ] && ok "the host shows its ID and code" || { bad "the host shows its ID and code"; cat "$WORK/host.log"; }
grep -q "in linea" "$WORK/host.log" && ok "the host is online" || bad "the host is online"

# the viewer, on the other screen
DISPLAY=:78 "$FELIDESK" view "$ID" --code "$CODE" --data "$WORK/viewer" --invite "$LINK" --name "Viewer di prova" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
  grep -q "Collegato a" "$WORK/viewer.log" && break
  sleep 1
done
grep -q "Richiesta di collegamento" "$WORK/host.log" && ok "the host asked before letting the viewer in" || bad "the host asked before letting the viewer in"
grep -q "accettato: vista e controllo" "$WORK/host.log" && ok "the request was accepted with control" || bad "the request was accepted with control"
grep -q "Collegato a Host di prova" "$WORK/viewer.log" && ok "the viewer is connected" || { bad "the viewer is connected"; cat "$WORK/viewer.log"; }
SAS_HOST=$(sed -n 's/.*codice di controllo: \([0-9 ]*\) .*/\1/p' "$WORK/host.log" | head -1)
echo "    control code seen by the host: $SAS_HOST"
sleep 3

# the picture of the other screen is in the window
PIXEL=$(DISPLAY=:78 "$XPROBE" pixel 480 270)
echo "    pixel in the middle of the viewer's window: $PIXEL (the shared screen is 32 96 192; H.264 changes the colours a little)"
set -- $PIXEL
near() { [ "$1" -ge $(($2 - 8)) ] && [ "$1" -le $(($2 + 8)) ]; }
if near "${1:-0}" 32 && near "${2:-0}" 96 && near "${3:-0}" 192; then ok "the viewer's window shows the other screen"; else bad "the viewer's window shows the other screen"; fi
grep -q "ATTIVO" "$WORK/host.log" && ok "the host says a session is active" || bad "the host says a session is active"

# the mouse: a position in the window becomes the same position on the shared screen
DISPLAY=:78 "$XPROBE" move 240 135
sleep 1
POINTER=$(DISPLAY=:77 "$XPROBE" pointer)
echo "    pointer of the shared screen: $POINTER (expected about 320 180)"
set -- $POINTER
if [ "${1:-0}" -ge 316 ] && [ "${1:-0}" -le 324 ] && [ "${2:-0}" -ge 176 ] && [ "${2:-0}" -le 184 ]; then ok "the mouse moves the pointer of the shared screen to the matching place"; else bad "the mouse moves the pointer of the shared screen to the matching place"; fi
DISPLAY=:78 "$XPROBE" click
sleep 1
grep -q "button 1" "$WORK/host-screen.log" && ok "a click arrives" || bad "a click arrives"
DISPLAY=:78 "$XPROBE" key 30
sleep 1
grep -q "key 97" "$WORK/host-screen.log" && ok "a key arrives (a)" || bad "a key arrives (a)"
DISPLAY=:78 "$XPROBE" text 20AC
sleep 1
grep -qE "key (8364|16785580)" "$WORK/host-screen.log" && ok "a character typed whatever the layout arrives" || bad "a character typed whatever the layout arrives"
# the indicator bar is on the shared screen while somebody is connected
BAR=$(DISPLAY=:77 "$XPROBE" pixel 600 5)
echo "    pixel of the indicator bar: $BAR"
case "$BAR" in "192 48 42"*|"191 47 41"*|"193 49 43"*) ok "the red bar is shown at the top of the shared screen" ;; *) bad "the red bar is shown at the top of the shared screen" ;; esac

# closing the viewer ends the session
for p in $PIDS; do :; done
pkill -f "felidesk view" 2>/dev/null
LEFT=0
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
  grep -q "FINE" "$WORK/host.log" && { LEFT=$i; break; }
  sleep 1
done
echo "    seconds until the host noticed: $LEFT (0 = never)"
[ "$LEFT" -gt 0 ] && ok "the host notices the viewer left" || bad "the host notices the viewer left"
BAR2=$(DISPLAY=:77 "$XPROBE" pixel 600 5)
[ "$BAR2" != "$BAR" ] && ok "the red bar is gone" || bad "the red bar is gone"

echo
echo "failures: $FAILS   (logs in $WORK)"
cp "$WORK"/*.log /tmp/ 2>/dev/null
exit $FAILS
