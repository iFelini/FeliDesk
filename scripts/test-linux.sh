#!/bin/sh
# Runs every check of the Linux version, with a virtual screen (Xvfb) where one is needed.
#   sh scripts/test-linux.sh [build/bin]
set -u
BIN=${1:-build/bin}
FAILS=0
run() {
  name=$1; shift
  printf '%-22s ' "$name"
  if out=$("$@" 2>&1); then
    echo "OK    $(echo "$out" | tail -1)"
  else
    echo "FAIL"; echo "$out" | tail -15 | sed 's/^/    /'; FAILS=$((FAILS + 1))
  fi
}
# a sound server of its own with two virtual outputs, for the audio check (none if PulseAudio is missing)
PAPID=""
start_pulse() {
  command -v pulseaudio >/dev/null 2>&1 && command -v pactl >/dev/null 2>&1 || return 1
  PADIR=$(mktemp -d /tmp/felidesk-pa.XXXXXX); chmod 777 "$PADIR"
  AS=""; [ "$(id -u)" = 0 ] && AS="runuser -u nobody --"   # PulseAudio does not run as root
  $AS env HOME="$PADIR" XDG_RUNTIME_DIR="$PADIR" PULSE_RUNTIME_PATH="$PADIR/run" pulseaudio -n --daemonize=yes --exit-idle-time=-1     --log-target="file:$PADIR/log" -L "module-native-protocol-unix auth-anonymous=1" -L "module-null-sink sink_name=fd_a"     -L "module-null-sink sink_name=fd_b" >/dev/null 2>&1 || return 1
  sleep 1.5
  PULSE_SERVER="unix:$PADIR/run/native"; export PULSE_SERVER
  pactl info >/dev/null 2>&1
}
Xvfb :77 -screen 0 1280x720x24 -nolisten tcp > /tmp/xvfb-test.log 2>&1 &
XPID=$!
trap 'kill $XPID 2>/dev/null; wait $XPID 2>/dev/null' EXIT
sleep 2
run selftest      "$BIN/felidesk_selftest"
[ -x "$BIN/felidesk_videocheck" ] && run videocheck "$BIN/felidesk_videocheck"
run x11check      env DISPLAY=:77 "$BIN/felidesk_x11check"
run pipelinecheck env DISPLAY=:77 "$BIN/felidesk_pipelinecheck"
run sessioncheck  env DISPLAY=:77 "$BIN/felidesk_sessioncheck"
[ -x "$BIN/felidesk_clipboardcheck" ] && run clipboardcheck env DISPLAY=:77 "$BIN/felidesk_clipboardcheck"
if [ -x "$BIN/felidesk_audiocheck" ]; then
  OLD_PULSE=${PULSE_SERVER-}
  if start_pulse; then
    run audiocheck "$BIN/felidesk_audiocheck" fd_a fd_b
    SINKS="fd_a fd_b"  # the check of the window uses the same server, later
  else
    echo "audiocheck             skipped (no PulseAudio to start)"
  fi
  [ -n "${SINKS:-}" ] || { if [ -n "$OLD_PULSE" ]; then PULSE_SERVER=$OLD_PULSE; export PULSE_SERVER; else unset PULSE_SERVER; fi; }
fi
kill $XPID 2>/dev/null; wait $XPID 2>/dev/null; trap - EXIT
run try-linux     sh "$(dirname "$0")/try-linux.sh" "$BIN/felidesk" "$BIN/felidesk_xprobe"
[ -x "$BIN/felidesk_guicheck" ] && run try-gui env FD_SINKS="${SINKS:-}" sh "$(dirname "$0")/try-gui.sh" "$BIN"
[ -x "$BIN/felidesk_guicheck" ] && run try-gui-wm env FD_WM=1 sh "$(dirname "$0")/try-gui.sh" "$BIN"
[ -x "$BIN/felidesk_guicheck" ] && run try-gui-composited env FD_COMPOSITED=1 sh "$(dirname "$0")/try-gui.sh" "$BIN"
[ -x "$BIN/felidesk_guicheck" ] && run try-mouse sh "$(dirname "$0")/try-mouse.sh" "$BIN"
[ -x "$BIN/felidesk_guicheck" ] && run try-keyboard sh "$(dirname "$0")/try-keyboard.sh" "$BIN"
[ -n "${SINKS:-}" ] && pkill -f "pulseaudio.*felidesk-pa" 2>/dev/null
run try-wayland   sh "$(dirname "$0")/try-wayland.sh" "$BIN"
if [ -x "$BIN/felidesk_traycheck" ] && command -v dbus-run-session >/dev/null 2>&1; then
  Xvfb :76 -screen 0 1280x800x24 -nolisten tcp > /tmp/xvfb-tray.log 2>&1 &
  TPID=$!
  sleep 1.5
  TDATA=$(mktemp -d /tmp/felidesk-tray.XXXXXX)
  run traycheck env DISPLAY=:76 LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 dbus-run-session -- "$BIN/felidesk_traycheck" "$BIN/felidesk" "$BIN/felidesk_guicheck" "$TDATA"
  kill $TPID 2>/dev/null; wait $TPID 2>/dev/null
fi
echo
[ $FAILS -eq 0 ] && echo "all checks passed" || echo "$FAILS check(s) FAILED"
exit $FAILS
