#!/bin/sh
# Tries that the mouse and the keys of a session never stay stuck, on one computer with two virtual
# screens (needs Xvfb): the computer that is controlled is :73, the one that controls it is :74. What is
# checked is what arrives on the controlled screen.
#
#   sh try-mouse.sh /path/to/bin     (the folder with felidesk, felidesk_guicheck, felidesk_xprobe)
set -u
BIN=${1:?path to the folder with the programs}
FELIDESK=$BIN/felidesk
G=$BIN/felidesk_guicheck
XPROBE=$BIN/felidesk_xprobe
WORK=$(mktemp -d /tmp/felidesk-mouse.XXXXXX)
PORT=22150
FAILS=0
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; pkill -P $$ 2>/dev/null; kill $(jobs -p) 2>/dev/null; }
trap cleanup EXIT
ok() { echo "[ OK ] $1"; }
bad() { echo "[FAIL] $1"; FAILS=$((FAILS + 1)); }
export LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8   # the texts the clicks below are measured on

Xvfb :73 -screen 0 1280x800x24 -nolisten tcp > "$WORK/xvfb73.log" 2>&1 & PIDS="$PIDS $!"
Xvfb :74 -screen 0 1280x800x24 -nolisten tcp > "$WORK/xvfb74.log" 2>&1 & PIDS="$PIDS $!"
sleep 2
DISPLAY=:73 "$XPROBE" paint 2060C0 150 > "$WORK/screen.log" 2>&1 & PIDS="$PIDS $!"
"$FELIDESK" server --data "$WORK/server" --port $PORT > "$WORK/server.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
INVITE=$(sed -n 's/.*invito: \(felidesk:\/\/[^ ]*\)/\1/p' "$WORK/server.log" | head -1)
[ -n "$INVITE" ] || { echo "no invite link in the server output"; cat "$WORK/server.log"; exit 1; }
LINK="felidesk://127.0.0.1:$PORT/#${INVITE##*#}"
mkdir -p "$WORK/home-host" "$WORK/home-viewer"
HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" --invite "$LINK" --name "Host GUI" > /dev/null
HOME="$WORK/home-viewer" "$FELIDESK" config --data "$WORK/viewer" --invite "$LINK" --name "Viewer GUI" > /dev/null
HID=$(HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" | sed -n 's/^ID: *//p' | tr -d ' ')
# the controlled computer without a window of its own: what it allows is answered here
mkfifo "$WORK/answers"
exec 3<>"$WORK/answers"
HOME="$WORK/home-host" DISPLAY=:73 "$FELIDESK" host --data "$WORK/host" < "$WORK/answers" > "$WORK/host.log" 2>&1 & PIDS="$PIDS $!"
HOME="$WORK/home-viewer" DISPLAY=:74 "$FELIDESK" --data "$WORK/viewer" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
DISPLAY=:74 "$G" wait "FeliDesk" 10 > /dev/null || { bad "the window opens"; exit 1; }
sleep 3
DISPLAY=:74 "$G" click 861 673; sleep 1       # what is new, closed
DISPLAY=:74 "$G" click 340 552; sleep 0.5
DISPLAY=:74 "$G" type "$HID"; sleep 0.5
DISPLAY=:74 "$G" click 620 552
sleep 3
echo c >&3
S="FeliDesk — Host GUI"
DISPLAY=:74 "$G" wait "$S" 20 > /dev/null && ok "the session starts" || { bad "the session starts"; tail -5 "$WORK/host.log" "$WORK/viewer.log"; exit 1; }
sleep 4

mark() { MARK=$(wc -l < "$WORK/screen.log"); }
since() { tail -n +$((MARK + 1)) "$WORK/screen.log"; }
show() { since | tail -4 | sed 's/^/    /'; }
m() { DISPLAY=:74 "$G" "$@"; }

# --- the ordinary: moves and clicks arrive, press and release
mark; m move 300 400; sleep 0.5; m click 300 400; sleep 1
since | grep -q "^button 1 " && since | grep -q "^release 1 " && ok "a click arrives, press and release" || { bad "a click arrives, press and release"; show; }
# what is really held stays held: a drag, and a key held while the mouse goes about
mark; m move 300 400; sleep 0.3; m down 1; sleep 0.3
for p in "420 430" "520 470" "600 500" "20 20" "620 510"; do m move $p; sleep 0.3; done
m up 1; sleep 0.8
[ "$(since | grep -c '^button 1 ')" = 1 ] && [ "$(since | grep -c '^release 1 ')" = 1 ] && since | tail -1 | grep -q "^release 1 " &&
    ok "a drag, also out of the window and back, is one press and one release at the end" ||
    { bad "a drag, also out of the window and back, is one press and one release at the end"; since | sed 's/^/    /' | tail -12; }
mark; m hold Shift_L; sleep 0.4
for p in "400 400" "440 430" "480 450"; do m move $p; sleep 0.5; done
KEPT=$(since | grep -c "^keyup 65505")
m let-go Shift_L; sleep 0.8
since | grep -q "^key 65505" && [ "$KEPT" = 0 ] && since | grep -q "^keyup 65505" &&
    ok "a key really held stays held while the mouse moves, and ends when released" ||
    { bad "a key really held stays held while the mouse moves, and ends when released"; show; }
# between one trial and the next: two whole clicks, so that a failure does not spill into what follows
settle() { m move 320 600; sleep 0.3; m click 320 600; sleep 0.4; m click 321 601; sleep 0.8; }

# --- a press on the toolbar whose release is lost, then a click on the picture: it must be whole
m lost-press "$S" 757 76; sleep 0.5
mark; m move 320 420; sleep 0.3; m click 320 420; sleep 1
since | grep -q "^release 1 " && ok "after a release lost on the toolbar, a click still ends" || { bad "after a release lost on the toolbar, a click still ends"; show; }
mark; m move 500 500; sleep 0.3; m move 520 520; sleep 1
since | grep -q "^motion " && ! since | tail -1 | grep -q held && ok "and the pointer moves freely afterwards" || { bad "and the pointer moves freely afterwards"; show; }

# --- a press on the picture whose release is lost: the next movement lets go over there
settle
mark; m lost-press "$S" 400 400; sleep 0.7
since | grep -q "^button 1 " || bad "the press arrives"
m move 450 450; sleep 0.3; m move 470 470; sleep 1
since | grep -q "^release 1 " && ok "a button whose release was lost here is let go over there" || { bad "a button whose release was lost here is let go over there"; show; }
mark; m move 600 400; sleep 0.3; m move 610 410; sleep 1
since | grep -q "^motion " && ! since | grep -q held && ok "no drag is left behind" || { bad "no drag is left behind"; show; }

# --- a modifier whose release is lost (a shortcut of the desktop): let go at the next movement
settle
mark; m lost-key "$S" Shift_L; sleep 0.7
since | grep -q "^key 65505" || { echo "    (the shift did not arrive)"; show; }
m move 640 420; sleep 0.3; m move 660 430; sleep 1
since | grep -q "^keyup 65505" && ok "a key whose release was lost here is let go over there" || { bad "a key whose release was lost here is let go over there"; show; }

# --- a press on a free part of the toolbar, release lost: the movements must not stay held back
settle
m lost-press "$S" 364 76; sleep 0.5
mark; m move 300 500; sleep 0.4; m move 330 520; sleep 1
since | grep -q "^motion " && ok "a hold on the toolbar whose release was lost does not stop the mouse" || { bad "a hold on the toolbar whose release was lost does not stop the mouse"; show; }

# --- where the mouse stops is where it is over there, however fast it got there
settle
m move 200 300; sleep 0.5
m moves 700 500 900 600; sleep 1
AT=$(DISPLAY=:73 "$XPROBE" pointer)
set -- $AT
# the picture is drawn from 64,40 on, nine tenths of its size
WX=$(( (900 - 64) * 10 / 9 )); WY=$(( (600 - 40) * 10 / 9 ))
dx=$(($1 - WX)); dy=$(($2 - WY))
[ ${dx#-} -le 4 ] && [ ${dy#-} -le 4 ] && ok "the pointer over there ends where it stopped here ($AT)" || bad "the pointer over there ends where it stopped here ($AT, wanted $WX $WY)"

# --- the permission taken away and given back while a button is held: all is let go and works again
mark; m move 400 400; sleep 0.3; m down 1; sleep 0.5
echo q >&3 2>/dev/null
sleep 0.2; m up 1; sleep 1
since | grep -q "^release 1 " && ok "the end of a session lets go of what was held" || { bad "the end of a session lets go of what was held"; show; }

echo
echo "failures: $FAILS   (logs in $WORK)"
exit $FAILS
