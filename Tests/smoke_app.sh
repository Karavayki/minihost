#!/usr/bin/env bash
# Smoke test of the real MiniHost binary.
#   1) First start: it logs the version it was built as, the window opens, the audio device
#      starts, it quits cleanly and saves a session.
#   2) Second start: it restores that session and quits cleanly.
#   3) With the session the GUI test leaves behind (real plugins): it restores it,
#      presses Play, and the log shows notes sent and sound at the output.
# Usage: smoke_app.sh <MiniHost binary> <output dir> <version, as in CMakeLists.txt>
set -u
if [ $# -ne 3 ]; then
    echo "usage: $0 <MiniHost binary> <output dir> <version>"
    exit 2
fi
APP="$1"
OUT="$2"
VERSION="$3"
LOG="$OUT/minihost.log"
GUI_DATA="$(dirname "$OUT")/gui/gui-data"

rm -rf "$OUT"
mkdir -p "$OUT"

fail() {
    echo "SMOKE FAIL: $*"
    echo "----- $LOG (last 80 lines) -----"
    tail -n 80 "$LOG" 2>/dev/null
    exit 1
}

run() {
    timeout 60 "$APP" --data-dir "$OUT" "$@" >"$OUT/stdout.txt" 2>&1
}

check_clean() {
    grep -q "app: exit" "$LOG" || fail "$1: no clean exit in the log"
    if grep -qiE "FATAL|UI stall" "$LOG"; then fail "$1: a crash or UI stall was logged"; fi
    if grep -q "no audio blocks were processed" "$LOG"; then fail "$1: the audio device stopped calling the sequencer"; fi
}

echo "== smoke 1: fresh start"
run --quit-after 4; rc=$?
[ $rc -eq 0 ] || fail "run 1 exit code $rc"
grep -qF "app: MiniHost $VERSION starting" "$LOG" || fail "run 1: the log doesn't say MiniHost $VERSION is starting"
grep -q "audio: device started" "$LOG" || fail "run 1: the audio device never started"
check_clean "run 1"
[ -f "$OUT/session.xml" ] || fail "run 1: no session.xml saved"

echo "== smoke 2: restart restores session"
: >"$LOG"
run --quit-after 3; rc=$?
[ $rc -eq 0 ] || fail "run 2 exit code $rc"
grep -q "session: restored" "$LOG" || fail "run 2: the session wasn't restored"
check_clean "run 2"

if [ -f "$GUI_DATA/session.xml" ] && [ -f "$GUI_DATA/settings.xml" ]; then
    echo "== smoke 3: real plugin session + autoplay"
    cp "$GUI_DATA/session.xml" "$GUI_DATA/settings.xml" "$OUT/"
    : >"$LOG"
    run --autoplay --quit-after 6; rc=$?
    [ $rc -eq 0 ] || fail "run 3 exit code $rc"
    grep -q "instantiated" "$LOG" || fail "run 3: no plugin loaded"
    grep -q "autoplay pressing Play" "$LOG" || fail "run 3: autoplay didn't run"
    # Heartbeat lines while playing look like: ... notes=12 (+8) ... peak=-14.2 dB ...
    grep -E "HB .*playing=1" "$LOG" | grep -qE "notes=[1-9]" || fail "run 3: no notes were sent while playing"
    grep -E "HB .*playing=1" "$LOG" | grep -qE "peak=-?[0-9]+\.[0-9] dB" || fail "run 3: silent while playing"
    check_clean "run 3"
else
    echo "== smoke 3 skipped: run the gui_e2e test first, it leaves a session with plugins"
fi

echo "SMOKE PASS"
