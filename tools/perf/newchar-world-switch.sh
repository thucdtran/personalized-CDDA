#!/bin/bash
# Reproduce: start a new character in one world, back out to the main menu, then
# start a new character in a world with different mods.  Before the fixes this
# crashed in the character creator (SIGSEGV in Item_factory::find_template from
# profession::items via player_difficulty, whose cached "average" NPC pointed at
# the first load's profession), or the reload failed with "invalid body part id"
# errors (registries and caches that DynamicDataLoader::unload_data did not clear
# kept the first world's mod content).  Pre-existing, not caused by threading.
# Happens with or without the background data load (background_load.h).
#
# Usage: tools/perf/newchar-world-switch.sh <cataclysm binary (curses)> <userdir>
# The user dir must have exactly two worlds, listed in this order in the world picker:
# FIRST (no characters, e.g. DDA + Magiclysm) and SECOND (with a saved character,
# different mods, e.g. DDA + Magiclysm + Mind over Matter + Xedra Evolved).
# Extra environment for the game goes in GAME_ENV, e.g. GAME_ENV="CATA_NO_BG_LOAD=1"
# to load without the background load (on by default).
# REVERSE=1 picks SECOND first, then FIRST (more mods first, then fewer).
# Prints PASS when the second character creator opens with no crash and no
# "ERROR :" line in debug.log, FAIL otherwise.
set -uo pipefail

BIN=$(realpath "$1")
USERDIR=$(realpath "$2")
OUT=$(mktemp -d)
rm -f "$USERDIR/config/debug.log" "$USERDIR/config/crash.log"
tmux kill-session -t nws 2>/dev/null || true
tmux new-session -d -s nws -x 120 -y 40 \
    "env ${GAME_ENV:-} $BIN --userdir $USERDIR/; echo \$? > $OUT/exit; sleep 600"

screen() { tmux capture-pane -p -t nws; }
wait_for() {
    for _ in $(seq 1 240); do
        if screen | grep -q "$1"; then return 0; fi
        if [ -f "$OUT/exit" ]; then return 1; fi
        sleep 0.5
    done
    return 1
}

sleep 1.5
tmux send-keys -t nws Space   # past the locale warning, if any
sleep 1
tmux send-keys -t nws Left    # New Game tab
sleep 0.5
tmux send-keys -t nws Enter   # Custom Character
wait_for "World selection" || { echo "FAIL: no world picker"; exit 1; }
pick() {   # $1 = FIRST or SECOND
    if [ "$1" = FIRST ]; then
        tmux send-keys -t nws Home; sleep 0.3; tmux send-keys -t nws Enter
    else
        tmux send-keys -t nws End; sleep 0.3; tmux send-keys -t nws Enter
        sleep 1
        tmux send-keys -t nws Y   # "create a new character anyway?" (SECOND has a save)
    fi
}
if [ "${REVERSE:-0}" = 1 ]; then A=SECOND; B=FIRST; else A=FIRST; B=SECOND; fi
pick $A
wait_for "SCENARIO" || { echo "FAIL: first character creator did not open"; exit 1; }
tmux send-keys -t nws Escape; sleep 1.5; tmux send-keys -t nws Y; sleep 2   # back out
tmux send-keys -t nws Enter   # Custom Character again
wait_for "World selection" || { echo "FAIL: no world picker (second time)"; exit 1; }
pick $B
result=FAIL
if wait_for "SCENARIO"; then
    sleep 3   # let it draw a few frames
    if [ ! -f "$OUT/exit" ] && ! screen | grep -q "error has occurred"; then
        result=PASS
    fi
fi
tmux kill-session -t nws 2>/dev/null || true
if [ -f "$USERDIR/config/crash.log" ]; then
    echo "crash.log: $(grep MESSAGE "$USERDIR/config/crash.log")"
fi
if grep -q "ERROR :" "$USERDIR/config/debug.log" 2>/dev/null; then
    grep -m3 "ERROR :" "$USERDIR/config/debug.log" | cut -c1-160
    result=FAIL
fi
echo "$result"
[ "$result" = PASS ]
