#!/usr/bin/env bash
# Cross-process A/B for a kill switch on the full reading-in-noise scene (rain, engine, fire,
# monsters, horde, talking NPCs). Same seed in both processes; each does a warm-up run, then
# dumps per-turn digests (RNG, activity, messages, monsters, NPCs, hordes, fields, scent).
#
#   tools/perf/reading-noise-ab.sh CATA_RAIN_DECAY_SKIP [turns]
set -euo pipefail
var=$1
turns=${2:-300}
dir=$(mktemp -d)
for v in 0 1; do
    env "$var=$v" CATA_RN_TURNS="$turns" CATA_RN_DIGEST_OUT="$dir/$v.txt" \
        ./tests/cata_test --rng-seed 7 "reading_noise_digest_dump" > /dev/null 2>&1
done
if cmp -s "$dir/0.txt" "$dir/1.txt"; then
    echo "$var: identical over $turns turns ($(wc -l < "$dir/0.txt") digest lines)"
else
    echo "$var: DIFFERENT"
    diff "$dir/0.txt" "$dir/1.txt" | head -20
    exit 1
fi
