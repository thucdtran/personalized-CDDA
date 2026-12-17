#!/usr/bin/env bash
# Old vs new vehicle paths, one process each: same seed, the CATA_NO_VEH_*
# kill switches off in one and on in the other, per-turn digests of every
# vehicle, the map around them and the RNG compared (tools/perf/VEHICLES.md).
#
#   tools/perf/vehicle-equivalence.sh [turns] [seed]
#
# Exit status 0 when the digests match.
set -euo pipefail
turns=${1:-60}
seed=${2:-7}
bin=${CATA_TEST:-./tests/cata_test}
dir=$(mktemp -d)
run() {
    CATA_PERF_VEH_TURNS=$turns CATA_PERF_VEH_DIGEST_OUT=$1 "${@:2}" "$bin" --rng-seed "$seed" \
        "perf_vehicle_digests" > "$1.log" 2>&1 || { echo "run failed, see $1.log"; exit 2; }
}
run "$dir/new" env
run "$dir/old" env CATA_NO_VEH_FLAG_BITS=1 CATA_NO_VEH_LAZY_CONTROLS=1 CATA_NO_VEH_RECHARGE_SKIP=1 \
    CATA_NO_VEH_CACHING_POS_ONCE=1 CATA_NO_VEH_SCENT_WALK=1
run "$dir/new2" env
head -1 "$dir/old"
head -1 "$dir/new"
if ! cmp -s <(tail -n +2 "$dir/new") <(tail -n +2 "$dir/new2"); then
    echo "same settings, two processes: digests differ (not reproducible)"
    exit 1
fi
if cmp -s <(tail -n +2 "$dir/old") <(tail -n +2 "$dir/new"); then
    echo "old and new paths: identical ($(($(wc -l < "$dir/new") - 1)) scene-turns)"
    rm -rf "$dir"
else
    echo "old and new paths differ:"
    diff <(tail -n +2 "$dir/old") <(tail -n +2 "$dir/new") | head -5
    echo "files in $dir"
    exit 1
fi
