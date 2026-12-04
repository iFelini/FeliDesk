#!/bin/sh
# Tries the keyboard between computers with different layouts, on one computer with two virtual screens
# (needs Xvfb and setxkbmap): the computer that is controlled is :78, the one that controls it is :79. Keys
# are pressed by their place, and what is checked is what they write on the controlled screen.
#
#   sh try-keyboard.sh /path/to/bin     (the folder with felidesk, felidesk_guicheck, felidesk_xprobe)
set -u
BIN=${1:?path to the folder with the programs}
FELIDESK=$BIN/felidesk
G=$BIN/felidesk_guicheck
XPROBE=$BIN/felidesk_xprobe
command -v setxkbmap > /dev/null || { echo "setxkbmap is missing: the keyboard is not tried"; exit 0; }
WORK=$(mktemp -d /tmp/felidesk-keys.XXXXXX)
PORT=22160
FAILS=0
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; pkill -P $$ 2>/dev/null; kill $(jobs -p) 2>/dev/null; }
trap cleanup EXIT
ok() { echo "[ OK ] $1"; }
bad() { echo "[FAIL] $1"; FAILS=$((FAILS + 1)); }
export LANG=C.UTF-8 LC_ALL=C.UTF-8   # English texts (the clicks below are measured on them) and dead keys

# -noreset: the layout set stays when the program that set it is gone
Xvfb :78 -screen 0 1280x800x24 -nolisten tcp -noreset > "$WORK/xvfb78.log" 2>&1 & PIDS="$PIDS $!"
Xvfb :79 -screen 0 1280x800x24 -nolisten tcp -noreset > "$WORK/xvfb79.log" 2>&1 & PIDS="$PIDS $!"
sleep 2
layouts() { DISPLAY=:78 setxkbmap -layout "$1" && DISPLAY=:79 setxkbmap -layout "$2"; }
layouts us fr || { echo "the layouts cannot be set"; exit 1; }
DISPLAY=:78 "$XPROBE" paint 2060C0 200 > "$WORK/screen.log" 2>&1 & PIDS="$PIDS $!"
"$FELIDESK" server --data "$WORK/server" --port $PORT > "$WORK/server.log" 2>&1 & PIDS="$PIDS $!"
sleep 3
INVITE=$(sed -n 's/.*invito: \(felidesk:\/\/[^ ]*\)/\1/p' "$WORK/server.log" | head -1)
[ -n "$INVITE" ] || { echo "no invite link in the server output"; cat "$WORK/server.log"; exit 1; }
LINK="felidesk://127.0.0.1:$PORT/#${INVITE##*#}"
mkdir -p "$WORK/home-host" "$WORK/home-viewer"
HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" --invite "$LINK" --name "Host GUI" > /dev/null
HOME="$WORK/home-viewer" "$FELIDESK" config --data "$WORK/viewer" --invite "$LINK" --name "Viewer GUI" > /dev/null
HID=$(HOME="$WORK/home-host" "$FELIDESK" config --data "$WORK/host" | sed -n 's/^ID: *//p' | tr -d ' ')
mkfifo "$WORK/answers"
exec 3<>"$WORK/answers"
HOME="$WORK/home-host" DISPLAY=:78 "$FELIDESK" host --data "$WORK/host" < "$WORK/answers" > "$WORK/host.log" 2>&1 & PIDS="$PIDS $!"
HOME="$WORK/home-viewer" DISPLAY=:79 "$FELIDESK" --data "$WORK/viewer" > "$WORK/viewer.log" 2>&1 & PIDS="$PIDS $!"
DISPLAY=:79 "$G" wait "FeliDesk" 10 > /dev/null || { bad "the window opens"; exit 1; }
sleep 3
DISPLAY=:79 "$G" click 861 673; sleep 1       # what is new, closed
DISPLAY=:79 "$G" click 340 552; sleep 0.5
# the digits of the ID by their place, with Shift as a French keyboard wants them
for c in $(echo "$HID" | tr -cd '0-9' | fold -w1); do
    n=$c; [ "$n" = 0 ] && n=10
    DISPLAY=:79 "$G" chord 42 $((n + 1)); sleep 0.05
done
sleep 0.5
DISPLAY=:79 "$G" click 620 552
sleep 3
echo c >&3
S="FeliDesk — Host GUI"
DISPLAY=:79 "$G" wait "$S" 20 > /dev/null && ok "the session starts (the ID typed on a French keyboard)" || {
    bad "the session starts"; DISPLAY=:79 "$G" shot "$WORK/nosession.png"; tail -5 "$WORK/host.log" "$WORK/viewer.log"; exit 1; }
sleep 4
DISPLAY=:79 "$G" move 400 400; sleep 0.3; DISPLAY=:79 "$G" click 400 400; sleep 1

mark() { MARK=$(wc -l < "$WORK/screen.log"); }
since() { tail -n +$((MARK + 1)) "$WORK/screen.log" | grep '^key'; }
show() { since | tr '\n' ' ' | sed 's/^/    arrived: /'; echo; }
m() { DISPLAY=:79 "$G" "$@"; }
# press CODE...: the keys by their place here
press() { mark; m chord "$@"; sleep 0.7; }
arrived() { since | grep -qx "key $1"; }
# nothing stays held: every key that went down came up
clean() { [ "$(since | grep -c '^key ')" -le "$(since | grep -c '^keyup ')" ]; }
check() { # name, wanted keysym, forbidden keysym or -
    if arrived "$2" && { [ "$3" = - ] || ! arrived "$3"; } && clean; then ok "$1"; else bad "$1"; show; fi
}
# held NAME KEYSYM-OF-MODIFIER KEYSYM: the key arrives while the modifier is down over there
held() {
    if since | awk -v m="$2" -v k="$3" '$1=="key" && $2==m {down=1} $1=="keyup" && $2==m {down=0} $1=="key" && $2==k && down {found=1} END {exit !found}' && clean
    then ok "$1"; else bad "$1"; show; fi
}

echo "--- a French keyboard here, an American one over there"
press 16;      check "the key marked A writes a (not q)" 97 113
press 42 16;   check "with Shift, A" 65 81
press 2;       check "the key marked & writes &" 38 49
press 42 2;    check "with Shift it writes 1 (not !)" 49 33
press 3;       check "é arrives, which the other keyboard does not have" 233 -
press 100 11;  check "AltGr writes @" 64 65027
press 100 18;  check "AltGr+E writes the euro sign" 8364 -
mark; m chord 26; sleep 0.4; m chord 18; sleep 0.9
check "a dead key and the next letter write one character (ê)" 234 101
mark; m chord 26; sleep 0.4; m chord 42 18; sleep 0.9
check "also with a capital (Ê)" 202 234
press 39;      check "the key marked M writes m (not ;)" 109 59
press 29 17;   held "Ctrl+Z is Ctrl+Z (not Ctrl+W)" 65507 122
press 29 30;   held "Ctrl+Q is Ctrl+Q (not Ctrl+A)" 65507 113
press 29 42 16; held "Ctrl+Shift+A" 65507 65
press 29 2;    held "Ctrl and the key of 1 is Ctrl+1" 65507 49
press 56 30;   held "Alt+Q" 65513 113
press 125 32;  held "Super+D" 65515 100
press 105;     check "the left arrow" 65361 -
press 63;      check "F5" 65474 -
press 29 63;   held "Ctrl+F5" 65507 65474
press 28;      check "Enter" 65293 -
press 14;      check "Backspace" 65288 -
press 111;     check "Delete" 65535 -
press 57;      check "the space bar" 32 -
press 71;      check "the keypad with Num Lock off moves (Home)" 65360 55
m chord 69; sleep 0.3
press 71;      check "with Num Lock on it writes 7" 55 65360
m chord 69; sleep 0.3
mark; m chord 58; sleep 0.4; m chord 16; sleep 0.8
check "Caps Lock here writes capitals, and stays here" 65 65509
press 3;       if since | grep -q '^key ' && clean; then ok "a key still works with Caps Lock on"; else bad "a key still works with Caps Lock on"; show; fi
m chord 58; sleep 0.3
press 16;      check "and small letters again afterwards" 97 65

echo "--- the same, with the physical keys chosen in the window"
# the keyboard button of the toolbar, the choice, and the button again to close
choose() { m click 702 76; sleep 0.6; m click "$1" 162; sleep 0.6; m click 702 76; sleep 0.8; }
choose 709
press 16;      check "the key marked A is the key in its place, read over there (q)" 113 97
press 26;      check "and a dead key is the key in its place ([)" 91 -
choose 556
press 16;      check "back to automatic: a again" 97 113

echo "--- an American keyboard here, a French one over there"
layouts fr us; sleep 2.5
press 16;      check "q writes q (not a)" 113 97
press 42 3;    check "Shift+2 writes @" 64 50
press 2;       check "1 writes 1 (not &)" 49 38
press 13;      check "= writes =" 61 -
press 29 44;   held "Ctrl+Z is Ctrl+Z (not Ctrl+W)" 65507 122
press 29 16;   held "Ctrl+Q is Ctrl+Q (not Ctrl+A)" 65507 113
press 42 40;   check "the double quote" 34 -

echo "--- French on both: the keys travel by their place, dead keys too"
layouts fr fr; sleep 2.5
press 16;      check "the key marked A writes a" 97 -
mark; m chord 26; sleep 0.4; m chord 18; sleep 0.9
if arrived 65106 && arrived 101 && clean; then ok "the dead key and the letter arrive as keys, composed over there"; else bad "the dead key and the letter arrive as keys"; show; fi
press 29 17;   held "Ctrl+Z" 65507 122

echo "--- American on both"
layouts us us; sleep 2.5
press 26;      check "[ writes [" 91 -
press 42 3;    held "Shift+2 is the keys themselves" 65505 64

echo
echo "failures: $FAILS   (logs in $WORK)"
exit $FAILS
