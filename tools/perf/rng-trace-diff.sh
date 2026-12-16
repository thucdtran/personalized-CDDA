#!/usr/bin/env bash
# Find the first differing RNG draw between two traces written by the
# determinism test (CATA_DET_RNG_TRACE=pfx writes pfx.1 and pfx.2) and print
# both callers' stacks, symbolised.
#
#   CATA_DET_RNG_TRACE=/tmp/rt ./tests/cata_test "[determinism]"
#   tools/perf/rng-trace-diff.sh /tmp/rt.1 /tmp/rt.2 [binary]
#
# Each trace line is: turn next-draw frame0 frame1 ... (frames are hex offsets
# into the executable). A line differs when either the engine state or the
# caller stack differs, so this finds both "someone drew a different number
# of times" and "someone drew in a different order".
set -euo pipefail
a=$1
b=$2
bin=${3:-tests/cata_test}
n=$(cmp <(tail -n +2 "$a") <(tail -n +2 "$b") 2>/dev/null | sed -n 's/.* line \([0-9]*\).*/\1/p' || true)
if [ -z "$n" ]; then
    echo "traces identical ($(($(wc -l < "$a") - 1)) draws)"
    exit 0
fi
line=$((n + 1))
echo "first difference at draw $n"
for f in "$a" "$b"; do
    l=$(sed -n "${line}p" "$f")
    echo "== $f: turn $(echo "$l" | cut -d' ' -f1) next-draw $(echo "$l" | cut -d' ' -f2)"
    # shellcheck disable=SC2046
    addr2line -f -C -i -p -e "$bin" $(echo "$l" | cut -d' ' -f3- | tr ' ' '\n' | grep -v '^0$' |
        while read -r x; do printf '0x%x\n' $((0x$x - 1)); done) | sed 's/^/    /'
done
echo "== context (5 draws before) in $a:"
sed -n "$((line > 6 ? line - 5 : 2)),${line}p" "$a" | cut -d' ' -f1-4
