#!/bin/bash
# Check that loading the game data in the background at the main menu gives the same
# result as loading it after the player picks the world.
#
# Usage: tools/perf/bg-load-equivalence.sh <cataclysm binary> <userdir> [world]
#
# The user dir must hold a world (default: the last played one) with a saved character;
# the curses build is driven through tmux.  The game is started twice with the same
# --seed: once with CATA_NO_BG_LOAD=1 (serial) and once with CATA_BG_LOAD=1.  Each run waits at
# the main menu (so the background load can finish), loads the first save of the world
# from the Load tab, and writes CATA_LOAD_DIGEST: a digest of the loaded item types,
# recipes, requirements, monsters, terrain and furniture, both random number engines
# after the data load and after the save load, and the avatar.  The two files must be
# identical, and the debug.log of the second run must say the background load was used.
# EXTRA_ENV is added to every run, e.g. EXTRA_ENV="CATA_NO_VERIFY_STAMP=1 CATA_NO_BLUEPRINT_CACHE=1"
# to load without the load cache (verification then runs on the worker).
set -euo pipefail

BIN=$(realpath "$1")
USERDIR=$(realpath "$2")
SEED=${SEED:-12345}
MENU_WAIT=${MENU_WAIT:-25}
OUT=$(mktemp -d)

run() {
    local label=$1
    shift
    rm -f "$OUT/$label.digest" "$USERDIR/config/debug.log"
    tmux kill-session -t bgeq 2>/dev/null || true
    tmux new-session -d -s bgeq -x 120 -y 40 \
        "env ${EXTRA_ENV:-} $* CATA_LOAD_RNG_TRACE=$OUT/$label.rng CATA_LOAD_DIGEST=$OUT/$label.digest $BIN --userdir $USERDIR/ --seed $SEED; sleep 600"
    # Past the locale warning, if any, to the main menu.
    for _ in $(seq 1 300); do
        screen=$(tmux capture-pane -p -t bgeq)
        if grep -q "warned" <<<"$screen"; then tmux send-keys -t bgeq Space; fi
        if grep -q "MOTD" <<<"$screen"; then break; fi
        sleep 0.1
    done
    sleep "$MENU_WAIT"
    # Load tab (selected when worlds exist) -> the selected world -> its first save.
    tmux send-keys -t bgeq Enter
    sleep 1
    tmux send-keys -t bgeq Enter
    for _ in $(seq 1 1800); do
        if tmux capture-pane -p -t bgeq | grep -q "Wield:"; then break; fi
        sleep 0.1
    done
    tmux kill-session -t bgeq
    cp "$USERDIR/config/debug.log" "$OUT/$label.log"
}

# A first load fills the load cache (load_cache.h); both compared runs then see the
# same cache state (verification skipped, blueprint censuses cached).
run warmup CATA_NO_BG_LOAD=1
run serial CATA_NO_BG_LOAD=1
run background CATA_BG_LOAD=1

echo "background run: $(grep -o 'Background data load [a-z ]*[:;][^\\n]*' "$OUT/background.log" | head -1)"
cmp -s <(tail -n +2 "$OUT/serial.rng.save" | cut -d" " -f1,2) <(tail -n +2 "$OUT/background.rng.save" | cut -d" " -f1,2) &&
    echo "RNG draw sequences identical ($(($(wc -l < "$OUT/serial.rng.save") - 1)) draws)" ||
    echo "RNG draw sequences differ"
if diff "$OUT/serial.digest" "$OUT/background.digest"; then
    echo "IDENTICAL ($(grep -c . "$OUT/serial.digest") lines) in $OUT"
else
    echo "DIFFERENT, see $OUT"
    exit 1
fi
