#!/usr/bin/env bash
# Replay a recorded wait in the tiles build, headless, with the waiting-screen frame
# cap off and on, at several emulated vsync rates (WAIT_REDRAW.md).
#
#   tools/perf/wait-redraw-ab.sh <bundle dir> [reps] [binary]
#
# <bundle dir>: a recording (cataclysm --record) that loads a save, waits, then saves
# and quits.  Each run copies the bundle's userdir, replays it with the SDL dummy video
# driver and CATA_REPLAY_EXIT=1, and prints the "Waiting screen:" line the game logs at
# the end of each wait (frames, frames the cap dropped, presents and ms presenting).
# CATA_DEBUG_EMULATE_VSYNC_HZ makes each present wait for the next tick of an N Hz
# clock, as a present with vsync does on a real display; a headless run has none.
set -euo pipefail
BUNDLE=${1:?usage: wait-redraw-ab.sh <bundle dir> [reps] [binary]}
REPS=${2:-2}
BIN=${3:-./cataclysm-tiles}
WORLD=$(sed -n 's/^WORLD //p' "$BUNDLE/input.log" | head -1)
[[ -x "$BIN" ]] || { echo "tiles binary not found: $BIN" >&2; exit 1; }
WORK=$(mktemp -d "${TMPDIR:-/tmp}/wait-redraw.XXXXXX")
for rep in $(seq 1 "$REPS"); do
    for hz in 0 60 120; do
        for cap in off on; do
            W="$WORK/$hz-$cap-$rep"
            mkdir -p "$W"
            cp -a "$BUNDLE/userdir/." "$W/"
            extra=()
            [[ $cap == off ]] && extra=(CATA_NO_WAIT_REDRAW_CAP=1)
            env SDL_VIDEO_DRIVER=dummy SDL_AUDIO_DRIVER=dummy CATA_REPLAY_EXIT=1 \
                CATA_DEBUG_EMULATE_VSYNC_HZ="$hz" "${extra[@]}" \
                "$BIN" --userdir "$W/" --world "$WORLD" --replay "$BUNDLE" > "$W/stdout.log" 2>&1 || true
            line=$(grep -o "Waiting screen:.*" "$W/config/debug.log" | tail -1 || true)
            printf "vsync %3s Hz  cap %-3s  run %s  %s\n" "$hz" "$cap" "$rep" "${line:-no wait line: see $W}"
        done
    done
done
