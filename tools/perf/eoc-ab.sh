#!/usr/bin/env bash
# Interleaved A/B of the effect-on-condition fast paths (tools/perf/EOC.md):
# the same cata_test binary runs the bench_eoc scenes with every EOC fast path
# off (A) and on (B), alternating A B A B ..., and prints per metric the median
# over the reps and the spread (min..max) of each side.
#
#   tools/perf/eoc-ab.sh [--reps N] [--mods m1,m2] [--hours H] [--only ids] [--out DIR]
#
# Run from the repository root after building tests/cata_test.
set -euo pipefail
REPS=3
MODS=""
HOURS=8
ONLY=""
OUT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --reps) REPS="$2"; shift 2 ;;
        --mods) MODS="$2"; shift 2 ;;
        --hours) HOURS="$2"; shift 2 ;;
        --only) ONLY="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option $1" >&2; exit 1 ;;
    esac
done
OUT="${OUT:-$( mktemp -d )}"
mkdir -p "$OUT"
MODARG=()
[ -n "$MODS" ] && MODARG=( "--mods=$MODS" )
OFF_ENV=( CATA_NO_EOC_NEAR_OM=1 CATA_NO_EOC_CONST_IDS=1 CATA_NO_EOC_EVENT_CTX=1 CATA_NO_EOC_MATH_ARGS=1 )
for rep in $( seq 1 "$REPS" ); do
    for side in off on; do
        rm -rf test_user_dir/achievements
        envs=( CATA_BENCH_WAIT_HOURS="$HOURS" CATA_BENCH_ONLY="$ONLY" )
        [ "$side" = off ] && envs+=( "${OFF_ENV[@]}" )
        echo "rep $rep: $side" >&2
        env "${envs[@]}" ./tests/cata_test --rng-seed 1 "${MODARG[@]}" bench_eoc 2>&1 |
            grep -a -o 'BENCH|.*' > "$OUT/${side}_${rep}.txt" || true
    done
done
python3 - "$OUT" "$REPS" <<'PY'
import sys, statistics, collections
out, reps = sys.argv[1], int(sys.argv[2])
vals = collections.defaultdict(lambda: {'off': [], 'on': []})
units = {}
order = []
for side in ('off', 'on'):
    for r in range(1, reps + 1):
        for line in open(f'{out}/{side}_{r}.txt'):
            _, key, v, unit, _label = line.rstrip('\n').split('|', 4)
            if key not in units:
                order.append(key)
            units[key] = unit
            vals[key][side].append(float(v))
print(f"| metric | unit | off (median) | off spread | on (median) | on spread | change |")
print("|---|---|---|---|---|---|---|")
for k in order:
    a, b = vals[k]['off'], vals[k]['on']
    if not a or not b:
        continue
    ma, mb = statistics.median(a), statistics.median(b)
    ch = f"{(mb - ma) / ma * 100:+.1f}%" if ma else "n/a"
    print(f"| {k} | {units[k]} | {ma:.3f} | {min(a):.3f}..{max(a):.3f} | {mb:.3f} | {min(b):.3f}..{max(b):.3f} | {ch} |")
PY
echo "raw output: $OUT" >&2
