#!/bin/bash
# Cross-check the operation census against callgrind (tools/perf/TURN_ANATOMY.md).
#
# Runs a census build's test binary under callgrind, collecting only inside
# game::do_turn(), with the census writing its JSON next to the callgrind file.
# Then compares census counts (all stages except outside_turn) with callgrind's
# exact call counts of the functions the counters sit in, and prints the
# inclusive instruction share of the main turn functions.
#
#   tools/perf/census-callgrind.sh OUTDIR [cata_test args...]
#   e.g. tools/perf/census-callgrind.sh /tmp/cg "op_census_counts_are_deterministic"
#        CATA_BENCH_TURNS=10 CATA_BENCH_ONLY=fight_turn tools/perf/census-callgrind.sh /tmp/cg bench_turns
#
# Needs a census build (make OP_CENSUS=1 ... TESTS=1) and valgrind. Slow: the
# data load runs under valgrind too (about 10 minutes on a 4-vCPU VM).
set -euo pipefail
out=${1:?usage: census-callgrind.sh OUTDIR [cata_test args...]}
shift
mkdir -p "$out"
here=$(cd "$(dirname "$0")/../.." && pwd)
bin=${CATA_TEST_BIN:-$here/tests/cata_test}
cd "$here"
CATA_OP_CENSUS_SYSTEM_MALLOC=1 CATA_OP_CENSUS_NO_INSTR=1 CATA_CENSUS_OUT="$out" \
    valgrind --tool=callgrind --callgrind-out-file="$out/callgrind.out" \
    --toggle-collect='game::do_turn()' --dump-instr=no \
    "$bin" --rng-seed 1 "$@" > "$out/run.log" 2>&1 || true
python3 "$here/tools/perf/census_report.py" --compare-callgrind "$out/callgrind.out" "$out"
