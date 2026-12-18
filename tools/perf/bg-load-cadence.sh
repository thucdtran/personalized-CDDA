#!/bin/bash
# Measure the load cadence at the main menu with the background data load
# (background_load.h), old behaviour against new, interleaved.
#
# Usage: tools/perf/bg-load-cadence.sh <cataclysm binary (curses)> <userdir> [reps]
#
# The user dir must hold one world with a saved character (first in the Load tab).
# Each run (curses build in tmux, same --seed):
#   1. the main menu appears; after MENU_DELAY seconds (default 1: the background
#      load is still running) Enter opens the Load tab's character list:
#      "open"  = Enter -> character list on screen
#   2. Enter on the first character:
#      "load1" = Enter -> first game frame (sidebar drawn)
#   3. save and quit back to the main menu; after MENU_DELAY, Enter, Enter again:
#      "open2" and "load2", the same for a second load in the same run
# Variants: old = CATA_NO_BG_LOAD_BROWSE=1 CATA_NO_BG_LOAD_PROGRESS=1
#   CATA_NO_BG_LOAD_EARLY_ERRORS=1 CATA_NO_BG_LOAD_TILESET=1 CATA_NO_BG_LOAD_AGAIN=1,
#   new = defaults.  Times are wall-clock from tmux polling (50 ms).  Each run also
#   writes CATA_LOAD_DIGEST; all runs must give the same digests.
# Prints one line per run and the median and range per variant and metric.
set -uo pipefail

BIN=$(realpath "$1")
USERDIR=$(realpath "$2")
REPS=${3:-3}
SEED=${SEED:-12345}
MENU_DELAY=${MENU_DELAY:-1}
OUT=$(mktemp -d)
OLD_ENV="CATA_NO_BG_LOAD_BROWSE=1 CATA_NO_BG_LOAD_PROGRESS=1 CATA_NO_BG_LOAD_EARLY_ERRORS=1 CATA_NO_BG_LOAD_TILESET=1 CATA_NO_BG_LOAD_AGAIN=1"

now_ms() { date +%s%3N; }
screen() { tmux capture-pane -p -t bgc; }
# wait_for <regex> [timeout s]: dismisses error pop-ups meanwhile; prints ms waited
wait_for() {
    local start end
    start=$(now_ms)
    end=$((start + ${2:-120} * 1000))
    while [ "$(now_ms)" -lt "$end" ]; do
        local s
        s=$(screen)
        if grep -qE "$1" <<<"$s"; then
            echo $(($(now_ms) - start))
            return 0
        fi
        if grep -q "space bar" <<<"$s"; then
            tmux send-keys -t bgc Space
        fi
        sleep 0.05
    done
    echo "TIMEOUT"
    return 1
}

run() {
    local label=$1 env=$2
    rm -f "$USERDIR/config/debug.log" "$OUT/$label.digest"
    tmux kill-session -t bgc 2>/dev/null || true
    tmux new-session -d -s bgc -x 120 -y 40 \
        "env LC_ALL=C.UTF-8 LANG=C.UTF-8 $env CATA_LOAD_DIGEST=$OUT/$label.digest $BIN --userdir $USERDIR/ --seed $SEED; sleep 600"
    wait_for "MOTD" 60 >/dev/null || { echo "$label: no menu"; return; }
    sleep "$MENU_DELAY"
    tmux send-keys -t bgc Enter
    local open1 load1 open2 load2
    open1=$(wait_for "Load character from")
    tmux send-keys -t bgc Enter
    load1=$(wait_for "Wield:" 180)
    sleep 2
    # save and quit to the main menu
    tmux send-keys -t bgc S
    wait_for "Save and quit" 20 >/dev/null
    tmux send-keys -t bgc Y
    wait_for "MOTD" 120 >/dev/null
    sleep "$MENU_DELAY"
    tmux send-keys -t bgc Enter
    open2=$(wait_for "Load character from")
    tmux send-keys -t bgc Enter
    load2=$(wait_for "Wield:" 180)
    sleep 2
    tmux send-keys -t bgc S
    wait_for "Save and quit" 20 >/dev/null
    tmux send-keys -t bgc Y
    wait_for "MOTD" 120 >/dev/null
    tmux kill-session -t bgc
    cp "$USERDIR/config/debug.log" "$OUT/$label.log"
    local used
    used=$(grep -c "Background data load used" "$OUT/$label.log")
    echo "$label open=$open1 load1=$load1 open2=$open2 load2=$load2 bg_used=$used"
    echo "$label $open1 $load1 $open2 $load2" >> "$OUT/times"
}

# A first start after a rebuild verifies the data (no load cache stamp yet), which
# draws random numbers: warm up once, not counted.
run warmup "" >/dev/null
rm -f "$OUT/times" "$OUT/warmup.digest"
for i in $(seq 1 "$REPS"); do
    run "old$i" "$OLD_ENV"
    run "new$i" ""
done

python3 - "$OUT/times" <<'EOF'
import sys, statistics
rows = [l.split() for l in open(sys.argv[1])]
for variant in ("old", "new"):
    vals = [r[1:] for r in rows if r[0].startswith(variant)]
    out = []
    for i, name in enumerate(("open", "load1", "open2", "load2")):
        xs = [int(v[i]) for v in vals if v[i].isdigit()]
        if xs:
            out.append(f"{name} median {statistics.median(xs)} ms [{min(xs)}-{max(xs)}]")
    print(variant + ": " + "; ".join(out))
EOF
first=$(ls "$OUT"/*.digest | head -1)
same=1
for d in "$OUT"/*.digest; do
    cmp -s "$first" "$d" || { same=0; echo "digest differs: $d"; }
done
[ $same = 1 ] && echo "digests identical across all runs ($(grep -c '^==' "$first") stages each)"
echo "logs in $OUT"
