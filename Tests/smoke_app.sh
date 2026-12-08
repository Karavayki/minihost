#!/usr/bin/env bash
# Smoke test of the real MiniHost binary.
#   1) First start: it logs the version it was built as, the window opens, the audio device
#      starts, it quits cleanly and saves a session.
#   2) Second start: it restores that session and quits cleanly.
#   3) With the session the GUI test leaves behind (real plugins), set to all 16 Simple
#      steps in Ping-pong: it restores it, presses Play, the log shows notes sent and
#      sound at the output, and the session is saved again with its 16 steps.
#   4) With a session saved by MiniHost 1.0.0 (Tests/fixtures): it loads its plugins, plays
#      it at its tempo and scale, and on quitting saves it in the v2 format.
#   5) It opens that saved session again, with the same sequencer, tempo, scale and plugins.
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

# Heartbeat lines while playing look like: ... notes=12 (+8) ... peak=-14.2 dB ...
check_played() {
    grep -E "HB .*playing=1" "$LOG" | grep -qE "notes=[1-9]" || fail "$1: no notes were sent while playing"
    grep -E "HB .*playing=1" "$LOG" | grep -qE "peak=-?[0-9]+\.[0-9] dB" || fail "$1: silent while playing"
}

check_plugins_loaded() {
    [ "$(grep -c "load: '.*' instantiated" "$LOG")" -eq "$2" ] || fail "$1: not all $2 plugins loaded"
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

# The session must come from a GUI test run on this build, not an older one that is still lying around
if [ -f "$GUI_DATA/session.xml" ] && [ -f "$GUI_DATA/settings.xml" ] && [ "$GUI_DATA/session.xml" -nt "$APP" ]; then
    echo "== smoke 3: real plugin session, all 16 Simple steps in Ping-pong, + autoplay"
    cp "$GUI_DATA/session.xml" "$GUI_DATA/settings.xml" "$OUT/"
    SIXTEEN='<SimpleSequence length="16" direction="pingPong"'
    sed -i -E "s|<SimpleSequence length=\"[0-9]+\" direction=\"[A-Za-z]+\"|$SIXTEEN|" "$OUT/session.xml"
    grep -q "$SIXTEEN" "$OUT/session.xml" || fail "run 3: couldn't set 16 steps in the GUI test's session"
    sed -i 's/ mode="pattern"/ mode="simple"/' "$OUT/session.xml"
    : >"$LOG"
    run --autoplay --quit-after 6; rc=$?
    [ $rc -eq 0 ] || fail "run 3 exit code $rc"
    grep -q "instantiated" "$LOG" || fail "run 3: no plugin loaded"
    grep -q "session: restored 16 Simple steps" "$LOG" || fail "run 3: the 16 steps weren't restored"
    grep -q "autoplay pressing Play" "$LOG" || fail "run 3: autoplay didn't run"
    grep -E "HB .*playing=1" "$LOG" | grep -q "mode=simple" || fail "run 3: not playing the Simple sequencer"
    grep -q "$SIXTEEN" "$OUT/session.xml" || fail "run 3: the saved session lost the 16 steps or Ping-pong"
    check_played "run 3"
    check_clean "run 3"
else
    echo "== smoke 3 skipped: run the gui_e2e test first, it leaves a session with plugins (and one older than the app is not used)"
    skipped=1
fi

V1_SESSION="$(dirname "$0")/fixtures/session-v1.0.0.xml"
V1_SLOTS=$(grep -c '<Slot ' "$V1_SESSION")
missing=$(grep -o 'file="[^"]*"' "$V1_SESSION" | cut -d '"' -f 2 | while read -r plugin; do [ -e "$plugin" ] || echo "$plugin"; done)
if [ -z "$missing" ]; then
    echo "== smoke 4: a session saved by MiniHost 1.0.0 + autoplay"
    rm -f "$OUT/settings.xml" # no scan results: the session alone is enough
    cp "$V1_SESSION" "$OUT/session.xml"
    : >"$LOG"
    run --autoplay --quit-after 6; rc=$?
    [ $rc -eq 0 ] || fail "run 4 exit code $rc"
    grep -q "session: saved before v2" "$LOG" || fail "run 4: the log doesn't say the session is from before v2"
    check_plugins_loaded "run 4" "$V1_SLOTS"
    # The Simple sequencer at the session's 97 BPM in C major, as the heartbeat shows them
    grep -E "HB .*playing=1" "$LOG" | grep -q "mode=simple, bpm=97, scale=C major" \
        || fail "run 4: not playing the Simple sequencer at 97 BPM in C major"
    check_played "run 4"
    check_clean "run 4"
    grep -q "<Patterns" "$OUT/session.xml" || fail "run 4: the session wasn't saved in the v2 format"
    [ "$(grep -c '<Slot ' "$OUT/session.xml")" -eq "$V1_SLOTS" ] || fail "run 4: the saved session lost plugins"

    echo "== smoke 5: the upgraded session opens again"
    : >"$LOG"
    run --quit-after 4; rc=$?
    [ $rc -eq 0 ] || fail "run 5 exit code $rc"
    grep -q "session: restored" "$LOG" || fail "run 5: the session wasn't restored"
    if grep -q "session: saved before v2" "$LOG"; then fail "run 5: the saved session still has no patterns"; fi
    grep -E "(STATE|HB) " "$LOG" | grep -q "mode=simple, bpm=97, scale=C major" \
        || fail "run 5: the saved session lost the sequencer, tempo or scale"
    check_plugins_loaded "run 5" "$V1_SLOTS"
    check_clean "run 5"
else
    echo "== smoke 4 and 5 skipped: the MiniHost 1.0.0 session needs" $missing
    skipped=1
fi

# ctest reports 77 as skipped, so a partial run never shows as a pass
if [ "${skipped:-0}" -eq 1 ]; then
    echo "SMOKE PASS, WITH SKIPS"
    exit 77
fi
echo "SMOKE PASS"
