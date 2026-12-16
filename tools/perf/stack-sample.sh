#!/usr/bin/env bash
# "Poor man's profiler": sample the main thread's stack with gdb every so often
# and count the most common stacks. Use it when perf isn't available or allowed,
# or to see exactly where a long freeze is stuck. It stops the game briefly at
# each sample, so prefer attach-profile.sh when you can.
#
#   tools/perf/stack-sample.sh [-p PID] [-n SAMPLES] [-i INTERVAL_S] [-o OUTFILE]
#
# Example: game freezes for 30 s -> run with -n 20 -i 1 during the freeze.
set -euo pipefail

PID=""
SAMPLES=20
INTERVAL=0.5
OUT=""
while getopts "p:n:i:o:h" opt; do
    case $opt in
        p) PID=$OPTARG ;;
        n) SAMPLES=$OPTARG ;;
        i) INTERVAL=$OPTARG ;;
        o) OUT=$OPTARG ;;
        h|*) sed -n '2,12p' "$0"; exit 0 ;;
    esac
done
command -v gdb >/dev/null || { echo "gdb not found" >&2; exit 1; }
PID=${PID:-$(pgrep -n -f 'cataclysm(-tiles)?( |$)' || pgrep -n cataclysm || true)}
[[ -n "$PID" ]] || { echo "No running cataclysm process found; pass -p PID." >&2; exit 1; }
OUT=${OUT:-stack-samples-$(date +%Y%m%d-%H%M%S).txt}

TMP=$(mktemp)
trap 'rm -f "$TMP"' EXIT
echo "Sampling PID $PID: $SAMPLES samples every ${INTERVAL}s"
for ((i = 1; i <= SAMPLES; i++)); do
    # Main thread only (thread 1); function names only, innermost first.
    gdb -p "$PID" -batch -nx -ex "set pagination off" -ex "thread 1" -ex "bt 60" 2>/dev/null |
        grep -E '^#[0-9]+' |
        sed -E 's/^#[0-9]+ +(0x[0-9a-f]+ in )?//; s/ \(.*$//; s/ at .*$//' |
        paste -sd ';' >> "$TMP"
    sleep "$INTERVAL"
done

{
    echo "== $SAMPLES samples of PID $PID, most common stacks (innermost first) =="
    sort "$TMP" | uniq -c | sort -rn | head -15 | while read -r count stack; do
        echo
        echo "[$count/$SAMPLES]"
        echo "$stack" | tr ';' '\n' | head -25 | sed 's/^/    /'
    done
    echo
    echo "== functions by number of samples they appear in =="
    tr ';' '\n' < "$TMP" | sort | uniq -c | sort -rn | head -40
} > "$OUT"
echo "Written to $OUT"
head -40 "$OUT"
