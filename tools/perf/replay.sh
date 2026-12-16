#!/usr/bin/env bash
# Replay a recording bundle made with `cataclysm --record` (or CATA_RECORD=1).
#
#   tools/perf/replay.sh [options] <bundle dir> [-- extra cataclysm args]
#
# Options:
#   -b BINARY       game binary (default: ./cataclysm-tiles or ./cataclysm)
#   -x              exit when the recording ends (default: hand control back to you)
#   -P              profile the whole replay (writes <userdir>/config/perf/profile-*.txt)
#   -f N            open the profile window at event N (see "M" lines in input.log)
#   -s MS           log every turn slower than MS (stall logger)
#   -r              also record a perf profile of the replay (needs perf; Linux)
#   -H              headless: SDL dummy video driver (tiles builds) / no terminal needed
#
# The bundle is never modified: its userdir is copied to a temp dir first.
set -euo pipefail

BIN=""
EXIT=0
PROFILE=0
FROM=""
STALL=""
PERF_RECORD=0
HEADLESS=0
while getopts "b:xPf:s:rHh" opt; do
    case $opt in
        b) BIN=$OPTARG ;;
        x) EXIT=1 ;;
        P) PROFILE=1 ;;
        f) FROM=$OPTARG ;;
        s) STALL=$OPTARG ;;
        r) PERF_RECORD=1 ;;
        H) HEADLESS=1 ;;
        h|*) sed -n '2,16p' "$0"; exit 0 ;;
    esac
done
shift $((OPTIND - 1))
BUNDLE=${1:?usage: replay.sh [options] <bundle dir>}
shift || true
[[ "${1:-}" == "--" ]] && shift

[[ -f "$BUNDLE/input.log" ]] || { echo "$BUNDLE/input.log not found" >&2; exit 1; }
WORLD=$(sed -n 's/^WORLD //p' "$BUNDLE/input.log" | head -1)
[[ -n "$WORLD" ]] || { echo "no WORLD line in input.log" >&2; exit 1; }

if [[ -z "$BIN" ]]; then
    for c in ./cataclysm-tiles ./cataclysm; do [[ -x "$c" ]] && BIN=$c && break; done
fi
[[ -x "$BIN" ]] || { echo "game binary not found; pass -b" >&2; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/cdda-replay.XXXXXX")
cp -a "$BUNDLE/userdir/." "$WORK/"
echo "Replaying $(grep -c '^E ' "$BUNDLE/input.log") events in world '$WORLD' (userdir $WORK)"

export CATA_REPLAY_EXIT=$EXIT
[[ $EXIT == 1 ]] || unset CATA_REPLAY_EXIT
[[ $PROFILE == 1 ]] && export CATA_REPLAY_PROFILE=1
[[ -n "$FROM" ]] && export CATA_REPLAY_PROFILE_FROM=$FROM
[[ -n "$STALL" ]] && export CATA_PERF_STALL_MS=$STALL
[[ $HEADLESS == 1 ]] && export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy

CMD=("$BIN" --userdir "$WORK/" --world "$WORLD" --replay "$BUNDLE" "$@")
if [[ $PERF_RECORD == 1 ]]; then
    PERF=${PERF:-$(command -v perf || ls /usr/lib/linux-tools/*/perf 2>/dev/null | head -1)}
    "$PERF" record -F 999 -g --call-graph fp -o "$WORK/perf.data" -- "${CMD[@]}" || true
    "$PERF" report -i "$WORK/perf.data" --no-children --stdio --percent-limit 0.5 --sort symbol \
        -g none > "$WORK/top-self.txt" 2>/dev/null || true
    echo "perf report: $WORK/top-self.txt"
else
    "${CMD[@]}" || true
fi
echo "Reports (if any): $WORK/config/perf/"
ls "$WORK/config/perf/" 2>/dev/null || true
