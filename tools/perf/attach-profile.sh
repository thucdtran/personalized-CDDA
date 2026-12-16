#!/usr/bin/env bash
# Attach `perf` to a running Cataclysm: DDA and record a CPU profile.
#
#   tools/perf/attach-profile.sh [-p PID] [-d SECONDS] [-F HZ] [-o OUTDIR]
#
# Without -d it records until you press Ctrl-C, so: start this, do the slow thing
# in the game, then Ctrl-C. Produces in OUTDIR:
#   perf.data              raw samples (open with `perf report -i ...`)
#   top-self.txt           functions by self time
#   top-inclusive.txt      functions by inclusive (children) time
#   callers.txt            call graph of the hottest functions
#   folded.txt             collapsed stacks (input for flame graphs)
#   flamegraph.svg         if FlameGraph's scripts are available (see README)
#
# Works with any build, but function names need symbols. Our profiling build
# (see README) keeps them and uses frame pointers for cheap, accurate stacks.
# If perf refuses to attach: sudo sysctl kernel.perf_event_paranoid=1
set -euo pipefail

PID=""
DURATION=""
FREQ=999
OUTDIR=""
while getopts "p:d:F:o:h" opt; do
    case $opt in
        p) PID=$OPTARG ;;
        d) DURATION=$OPTARG ;;
        F) FREQ=$OPTARG ;;
        o) OUTDIR=$OPTARG ;;
        h|*) sed -n '2,20p' "$0"; exit 0 ;;
    esac
done

PERF=${PERF:-$(command -v perf || ls /usr/lib/linux-tools/*/perf 2>/dev/null | head -1 || true)}
if [[ -z "$PERF" ]]; then
    echo "perf not found. Install linux-tools (Ubuntu: sudo apt install linux-tools-generic)," >&2
    echo "or use tools/perf/stack-sample.sh (gdb based) instead." >&2
    exit 1
fi

if [[ -z "$PID" ]]; then
    PID=$(pgrep -n -f 'cataclysm(-tiles)?( |$)' || pgrep -n cataclysm || true)
fi
if [[ -z "$PID" ]]; then
    echo "No running cataclysm process found; pass -p PID." >&2
    exit 1
fi

OUTDIR=${OUTDIR:-perf-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUTDIR"
DATA="$OUTDIR/perf.data"

# Frame-pointer stacks if the binary has them (our profiling build does);
# otherwise DWARF unwinding, which is heavier but works on any -g build.
CALLGRAPH=fp
if ! readelf -S "/proc/$PID/exe" 2>/dev/null | grep -q '\.debug_info'; then
    echo "note: no DWARF debug info in the binary; function names may be missing." >&2
fi
if [[ "${CALLGRAPH_MODE:-}" == "dwarf" ]]; then
    CALLGRAPH="dwarf,16384"
fi

echo "Profiling PID $PID at ${FREQ} Hz -> $OUTDIR"
if [[ -n "$DURATION" ]]; then
    echo "Recording for ${DURATION}s. Do the slow thing in game now."
    "$PERF" record -F "$FREQ" -g --call-graph "$CALLGRAPH" -p "$PID" -o "$DATA" -- sleep "$DURATION" \
        2> >(grep -v "^\[ perf record" >&2) || true
else
    echo "Recording. Do the slow thing in game, then press Ctrl-C here."
    trap ':' INT
    "$PERF" record -F "$FREQ" -g --call-graph "$CALLGRAPH" -p "$PID" -o "$DATA" \
        2> >(grep -v "^\[ perf record" >&2) || true
    trap - INT
fi

echo "Writing reports..."
"$PERF" report -i "$DATA" --no-children --stdio --percent-limit 0.5 --sort symbol \
    -g none 2>/dev/null > "$OUTDIR/top-self.txt" || true
"$PERF" report -i "$DATA" --children --stdio --percent-limit 2 --sort symbol \
    -g none 2>/dev/null > "$OUTDIR/top-inclusive.txt" || true
"$PERF" report -i "$DATA" --no-children --stdio --percent-limit 3 --sort symbol \
    -g caller,0.5,callee,function,percent 2>/dev/null > "$OUTDIR/callers.txt" || true
"$PERF" script -i "$DATA" 2>/dev/null | awk -f "$(dirname "$0")/stackcollapse-perf.awk" \
    > "$OUTDIR/folded.txt" || true

FG=${FLAMEGRAPH_DIR:-}
if [[ -n "$FG" && -x "$FG/flamegraph.pl" ]]; then
    "$FG/flamegraph.pl" --title "CDDA $(date)" "$OUTDIR/folded.txt" > "$OUTDIR/flamegraph.svg"
elif command -v flamegraph.pl >/dev/null; then
    flamegraph.pl --title "CDDA $(date)" "$OUTDIR/folded.txt" > "$OUTDIR/flamegraph.svg"
elif command -v inferno-flamegraph >/dev/null; then
    inferno-flamegraph < "$OUTDIR/folded.txt" > "$OUTDIR/flamegraph.svg"
fi

echo
echo "Top functions by self time:"
grep -E '^\s+[0-9]' "$OUTDIR/top-self.txt" | head -25 || true
echo
echo "Reports in $OUTDIR/"
