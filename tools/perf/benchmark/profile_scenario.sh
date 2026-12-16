#!/bin/bash
# usage: prof.sh NAME "test filter" [ENV=VAL ...]
S=${BENCH_DIR:?}/prof; mkdir -p $S
P=${PERF:-perf}
name=$1; filt=$2; shift 2
cd ${AFTER_TREE:?}
env "$@" $P record -F ${FREQ:-1999} -g --call-graph fp -o $S/$name.data -- ./tests/cata_test "$filt" > $S/$name.out 2>&1
$P script -i $S/$name.data 2>/dev/null | awk -f tools/perf/stackcollapse-perf.awk > $S/$name.folded
rm -f $S/$name.data
echo "$name done: $(wc -l < $S/$name.folded) stacks"
