#!/usr/bin/env bash
# Interleaved A/B of the e-file scenes: the fast paths on (A) and off (B: the
# variables in BENV, default both kill switches), same binary, REPS rounds
# (default 3), A and B alternating. Prints every BENCH line with its mode and
# round, then the median over rounds per scene and mode. See tools/perf/EFILES.md.
#   tools/perf/efiles-ab.sh [reps] [scene,scene,...]
#   BENV="CATA_NO_AGGREGATE_FASTPATH=1" tools/perf/efiles-ab.sh 3   # one switch only
set -euo pipefail
cd "$(dirname "$0")/../.."
REPS=${1:-3}
SCENES=${2:-efile_turn,efile_turn_empty,efile_copy_start,efile_copy_turn,efile_inventory_open,efile_read_list,efile_examine,efile_info,efile_info_known,efile_names,efile_name_mixed}
BENV=${BENV:-CATA_NO_EFILE_FASTPATH=1 CATA_NO_AGGREGATE_FASTPATH=1}
OUT=$(mktemp -d)
for r in $(seq 1 "$REPS"); do
    for mode in A B; do
        for set in turns menus; do
            rm -rf test_user_dir/achievements
            if [ "$mode" = B ]; then
                env $BENV CATA_BENCH_ONLY="$SCENES" ./tests/cata_test --rng-seed 1 "bench_$set" 2>&1 |
                    grep '^BENCH|' | sed "s/^/$mode|$r|/" >> "$OUT/all.txt" || true
            else
                CATA_BENCH_ONLY="$SCENES" ./tests/cata_test --rng-seed 1 "bench_$set" 2>&1 |
                    grep '^BENCH|' | sed "s/^/$mode|$r|/" >> "$OUT/all.txt" || true
            fi
        done
    done
done
cat "$OUT/all.txt"
python3 - "$OUT/all.txt" <<'PY'
import sys, collections, statistics
d = collections.defaultdict(list)
for line in open(sys.argv[1]):
    mode, rep, _, sid, val, unit, *_ = line.rstrip('\n').split('|')
    d[(sid, mode)].append(float(val))
ids = sorted({k[0] for k in d})
print("\nscene | fast paths on (A) median | off (B) median | B/A | A runs | B runs")
for i in ids:
    a, b = d.get((i, 'A'), []), d.get((i, 'B'), [])
    ma = statistics.median(a) if a else float('nan')
    mb = statistics.median(b) if b else float('nan')
    ratio = mb / ma if a and b and ma > 0 else float('nan')
    print(f"{i} | {ma:.3f} | {mb:.3f} | {ratio:.2f} | {' '.join(f'{x:.2f}' for x in a)} | {' '.join(f'{x:.2f}' for x in b)}")
PY
