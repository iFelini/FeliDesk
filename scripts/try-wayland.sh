#!/bin/sh
# Tries being controlled on a Wayland desktop on one computer: a Sway without a screen (the same protocols as
# niri and Hyprland) is the computer that is controlled, a virtual X screen (Xvfb :78) is the one of who
# watches. A Wayland terminal (foot) on the controlled desktop writes down the keys and the clicks that reach
# it. Needs sway, foot and Xvfb; XWayland is not needed (a plain X screen, :76, serves the few X things).
#
#   sh try-wayland.sh /path/to/bin       (the folder with felidesk and felidesk_xprobe)
set -u
BIN=${1:?path to the folder with the programs}
FELIDESK=$BIN/felidesk
XPROBE=$BIN/felidesk_xprobe
command -v sway >/dev/null 2>&1 && command -v foot >/dev/null 2>&1 || { echo "sway or foot is missing: skipped"; exit 0; }
WORK=$(mktemp -d /tmp/felidesk-wayland.XXXXXX)
PORT=22200
FAILS=0
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; pkill -P $$ 2>/dev/null; kill $(jobs -p) 2>/dev/null; }
trap cleanup EXIT
ok() { echo "[ OK ] $1"; }
bad() { echo "[FAIL] $1"; FAILS=$((FAILS + 1)); }

# --- a Wayland session of its own: Sway on no screen, drawing in memory, one output of 1280x720
mkdir -m 700 "$WORK/run"
cat > "$WORK/sway.conf" <<EOF
output HEADLESS-1 resolution 1280x720 position 0 0
output * bg #7030A0 solid_color
xwayland disable
focus_follows_mouse no
default_border none
exec sh -c 'echo "\$SWAYSOCK" > $WORK/socket; echo "\$WAYLAND_DISPLAY" > $WORK/session'
EOF
env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$WORK/run" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
  WLR_RENDERER=pixman sway -c "$WORK/sway.conf" > "$WORK/sway.log" 2>&1 & PIDS="$PIDS $!"
for i in 1 2 3 4 5 6 7 8 9 10; do [ -s "$WORK/session" ] && break; sleep 1; done
WL=$(cat "$WORK/session" 2>/dev/null)
[ -n "$WL" ] || { echo "sway did not start"; tail -20 "$WORK/sway.log"; exit 1; }
echo "    wayland session: $WL"
in_session() { env XDG_RUNTIME_DIR="$WORK/run" WAYLAND_DISPLAY="$WL" "$@"; }

Xvfb :76 -screen 0 1280x720x24 -nolisten tcp > "$WORK/xvfb76.log" 2>&1 & PIDS="$PIDS $!"
Xvfb :78 -screen 0 1280x720x24 -nolisten tcp > "$WORK/xvfb78.log" 2>&1 & PIDS="$PIDS $!"
sleep 1.5

# the terminal that fills the controlled desktop: green, told to report the clicks, every byte it gets is kept
cat > "$WORK/listen.sh" <<EOF
stty -echo -icanon -isig min 1 time 0
printf '\\033[?1000h\\033[?1006h'
sleep 1
stty size > "$WORK/size"
printf '\\033[H\\033[41m          \\033[0m'
exec cat > "$WORK/keys"
EOF
COLORS=colors  # newer versions of the terminal call the section colors-dark
foot --check-config -o colors-dark.background=30a050 >/dev/null 2>&1 && COLORS=colors-dark
in_session foot -o $COLORS.background=30a050 -o $COLORS.alpha=1.0 -o main.pad=0x0 sh "$WORK/listen.sh" > "$WORK/foot.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
[ -s "$WORK/size" ] || { echo "the terminal did not start"; tail "$WORK/foot.log"; exit 1; }

# the characters the terminal has received, without the reports of the mouse
typed() { tr '\033' '~' < "$WORK/keys" | sed 's/~\[<[0-9;]*[Mm]//g'; }
# before anything else has a keyboard in this session: one with the French layout. Ctrl+Z, which arrives as
# its letter, must be the key that is Z there; A, @ and 1 are typed on their own keys, with Shift and AltGr
in_session env DISPLAY=:76 FELIDESK_BACKEND=wayland XKB_DEFAULT_LAYOUT=fr "$XPROBE" meaning 5A 41 40 31; sleep 1.5
FR=$(typed)
FRHEX=$(printf %s "$FR" | od -An -tx1 | tr -d ' \n')
[ "$FRHEX" = "1a414031" ] && ok "on a French keyboard: Ctrl+Z, A, @ and 1" || bad "on a French keyboard: Ctrl+Z, A, @ and 1 (arrived: $FRHEX)"
# the euro sign is typed on a key that X programs receive too (up to 247 here, 255 as X counts), not on the
# one the map has for it far beyond
EUROKEY=$(in_session env DISPLAY=:76 FELIDESK_BACKEND=wayland XKB_DEFAULT_LAYOUT=fr WAYLAND_DEBUG=1 "$XPROBE" text 20AC 2>&1 |
  sed -n 's/.*zwp_virtual_keyboard_v1[#@][0-9]*\.key([0-9]*, \([0-9]*\), 1).*/\1/p' | head -1)
[ -n "$EUROKEY" ] && [ "$EUROKEY" -le 247 ] && ok "the euro sign on a key every program receives (key $EUROKEY)" || bad "the euro sign on a key every program receives (key ${EUROKEY:-none})"
sleep 0.5
FR=$(typed)  # what was typed up to here: the checks below look at what comes after it

"$FELIDESK" server --data "$WORK/server" --port $PORT > "$WORK/server.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
INVITE=$(sed -n 's/.*invito: \(felidesk:\/\/[^ ]*\)/\1/p' "$WORK/server.log" | head -1)
[ -n "$INVITE" ] || { echo "no invite link"; cat "$WORK/server.log"; exit 1; }
LINK="felidesk://127.0.0.1:$PORT/#${INVITE##*#}"
mkdir -p "$WORK/home"
( sleep 7; echo c; sleep 90 ) | in_session env DISPLAY=:76 FELIDESK_BACKEND=wayland HOME="$WORK/home" "$FELIDESK" host --data "$WORK/host" --invite "$LINK" --name "Host Wayland" > "$WORK/host.log" 2>&1 & PIDS="$PIDS $!"
sleep 5
ID=$(sed -n 's/^  ID: *\([0-9 ]*\)$/\1/p' "$WORK/host.log" | head -1 | tr -d ' ')
CODE=$(sed -n 's/^  Codice: *\([A-Z0-9]*\).*/\1/p' "$WORK/host.log" | head -1)
grep -q "ATTENZIONE" "$WORK/host.log" && bad "no warning that this session cannot be controlled" || ok "no warning that this session cannot be controlled"
env -u WAYLAND_DISPLAY DISPLAY=:78 "$FELIDESK" view "$ID" --code "$CODE" --data "$WORK/viewer" --invite "$LINK" --name "Viewer" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18; do grep -q "Collegato a" "$WORK/viewer.log" && break; sleep 1; done
grep -q "Collegato a Host Wayland" "$WORK/viewer.log" && ok "the viewer is connected" || { bad "the viewer is connected"; cat "$WORK/viewer.log" "$WORK/host.log"; }
sleep 4
grep -q "capture: Wayland" "$WORK/host/felidesk.log" && ok "the picture is taken from the compositor" || bad "the picture is taken from the compositor"
v() { env -u WAYLAND_DISPLAY DISPLAY=:78 "$XPROBE" "$@"; }
PIXEL=$(v pixel 700 400)
echo "    pixel of the viewer's window: $PIXEL (the terminal on the Wayland desktop is 48 160 80)"
near() { [ "$1" -ge $(($2 - 12)) ] && [ "$1" -le $(($2 + 12)) ]; }
set -- $PIXEL
if near "${1:-0}" 48 && near "${2:-0}" 160 && near "${3:-0}" 80; then ok "the viewer sees the Wayland desktop"; else bad "the viewer sees the Wayland desktop"; fi

# the window of the viewer is 960x540: its point (240,135) is a quarter across and down of the other screen
v move 240 135; sleep 1.5
v click; sleep 1.5
v key 30; sleep 1.5
v text 20AC; sleep 2
v key 30; sleep 2
GOT=$(od -An -c "$WORK/keys" | tr -s ' \n' ' ')
echo "    the terminal received:$GOT"
# a click is reported as  ESC [ < 0 ; column ; row M
set -- $(cat "$WORK/size")
ROWS=$1; COLS=$2
CLICK=$(tr '\033' '~' < "$WORK/keys" | grep -ao '~\[<0;[0-9]*;[0-9]*M' | head -1 | sed 's/.*<0;\([0-9]*\);\([0-9]*\)M/\1 \2/')
echo "    click at column and row: ${CLICK:-none} of $COLS x $ROWS (a quarter is $((COLS / 4)) $((ROWS / 4)))"
set -- ${CLICK:-0 0}
if [ "$1" -ge $((COLS / 4 - 3)) ] && [ "$1" -le $((COLS / 4 + 3)) ] && [ "$2" -ge $((ROWS / 4 - 2)) ] && [ "$2" -le $((ROWS / 4 + 2)) ]; then
  ok "a click arrives at the matching place of the Wayland desktop"
else
  bad "a click arrives at the matching place of the Wayland desktop"
fi
TEXT=$(typed); TEXT=${TEXT#"$FR"}
echo "    typed: $TEXT"
[ "$TEXT" = "a€a" ] && ok "keys arrive, also a character the keyboard of the session has not, and the keyboard is as before after it" || bad "keys arrive, also a character the keyboard of the session has not, and the keyboard is as before after it"

# Shift told down more than once, as a held key repeats, then released: it must not stay held
in_session env DISPLAY=:76 FELIDESK_BACKEND=wayland "$XPROBE" held 42 30; sleep 1.5
TEXT=$(typed); TEXT=${TEXT#"$FR"}
[ "$TEXT" = "a€aa" ] && ok "a Shift told down again and again ends when it is released" || bad "a Shift told down again and again ends when it is released ($TEXT)"

# a turned or mirrored screen: the picture is taken upright (the red mark of the terminal stays at the top
# left) and a click goes where it was aimed
probe() { in_session env DISPLAY=:76 FELIDESK_BACKEND=wayland "$XPROBE" "$@"; }
SOCKET=$(cat "$WORK/socket")
for T in 90 180 270 flipped flipped-90 flipped-180 flipped-270 normal; do
  swaymsg -s "$SOCKET" output HEADLESS-1 transform "$T" > /dev/null; sleep 1.5
  case $T in 90 | 270 | flipped-90 | flipped-270) W=720; H=1280 ;; *) W=1280; H=720 ;; esac
  SIZE=$(probe size)
  set -- $(probe pixel 12 6); MARK="$*"
  set -- $MARK
  RED=0; [ "${1:-0}" -ge 150 ] && [ "${2:-255}" -le 110 ] && RED=1
  set -- $(probe pixel $((W - 12)) 6)
  near "${2:-0}" 160 || RED=0
  probe tap $((W / 4)) $((H / 4)); sleep 0.5
  set -- $(tr '\033' '~' < "$WORK/keys" | grep -ao '~\[<0;[0-9]*;[0-9]*M' | tail -1 | sed 's/.*<0;\([0-9]*\);\([0-9]*\)M/\1 \2/')
  C=${1:-0}; R=${2:-0}
  WC=$((W / 4 * COLS / 1280)); WR=$((H / 4 * ROWS / 720))
  if [ "$SIZE" = "$W $H (monitor $W $H)" ] && [ $RED = 1 ] && [ $C -ge $((WC - 3)) ] && [ $C -le $((WC + 3)) ] && [ $R -ge $((WR - 2)) ] && [ $R -le $((WR + 2)) ]; then
    ok "screen turned $T: seen upright, and the click goes where it was aimed"
  else
    bad "screen turned $T (size $SIZE, mark $MARK, click $C $R instead of about $WC $WR)"
  fi
done

grep -i -E "wayland|compositor|refused" "$WORK/host/felidesk.log" | tail -4 | sed 's/^/    log: /'
echo
echo "failures: $FAILS   (logs in $WORK)"
exit $FAILS
