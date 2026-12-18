#!/usr/bin/env bash
# Compare game performance between two commits: builds both, runs the bench
# scenes (tests/perf_bench_test.cpp) alternately, and reports base vs head with
# the run-to-run spread. Rows where head is clearly slower are marked REGRESSION.
#
#   tools/perf/bench.sh --base <commit> [--head <commit|worktree>] [--reps N]
#                       [--set turns,menus,load] [--json out.json] [--md out.md]
#                       [--cache DIR] [--jobs N] [--only id1,id2]
#
#   --base   commit to compare against (built in a cached worktree)
#   --head   commit (cached worktree) or a directory holding a checkout, built
#            in place. Default: this checkout.
#   --reps   repetitions per side (default 3); runs interleave base, head, base, head...
#   --set    scene sets: turns, menus, load (default all three)
#   --only   only these scene ids (see tests/perf_bench_test.cpp)
#   --cache  where worktrees and run output live (default ~/.cache/cata-bench)
#   --build-only  prepare and build both trees, run nothing
#
# The bench scenes come from THIS checkout: tests/perf_bench_test.cpp and
# tests/perf_bench_compat.h are copied into every tree, so an old commit runs
# the same scenes as the new one. Other *_test.cpp files are left out of cached
# worktrees to shorten their builds. No game code is touched.
#
# Portable to macOS (bash 3.2, Apple clang): no GNU-only options are used.

set -euo pipefail

REPO="$( cd "$( dirname "${BASH_SOURCE[0]}" )/../.." && pwd )"
BASE=""
HEAD=""
REPS=3
SETS="turns,menus,load"
JSON_OUT=""
MD_OUT=""
ONLY=""
CACHE="${CATA_BENCH_CACHE:-$HOME/.cache/cata-bench}"
JOBS="$( getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4 )"
BUILD_ONLY=0

usage() {
    sed -n '2,25p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    exit "${1:-0}"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --base) BASE="$2"; shift 2 ;;
        --head) HEAD="$2"; shift 2 ;;
        --reps) REPS="$2"; shift 2 ;;
        --set) SETS="$2"; shift 2 ;;
        --json) JSON_OUT="$2"; shift 2 ;;
        --md) MD_OUT="$2"; shift 2 ;;
        --only) ONLY="$2"; shift 2 ;;
        --cache) CACHE="$2"; shift 2 ;;
        --jobs) JOBS="$2"; shift 2 ;;
        --build-only) BUILD_ONLY=1; shift ;;
        -h|--help) usage 0 ;;
        *) echo "unknown option: $1" >&2; usage 1 ;;
    esac
done
[ -n "$BASE" ] || { echo "--base is required" >&2; usage 1; }

mkdir -p "$CACHE"
CACHE="$( cd "$CACHE" && pwd )"
BENCH_FILES="tests/perf_bench_test.cpp tests/perf_bench_compat.h"

CXXFLAGS_BENCH="-fno-omit-frame-pointer"
if [ "$( uname -s )" != "Darwin" ]; then
    CXXFLAGS_BENCH="$CXXFLAGS_BENCH -mno-omit-leaf-frame-pointer"
fi
MAKE_ARGS="RELEASE=1 TILES=0 SOUND=0 BACKTRACE=1 LOCALIZE=0 CCACHE=1 TESTS=1 RUNTESTS=0 ASTYLE=0 LINTJSON=0"
if [ "$( uname -s )" = "Darwin" ]; then
    # macOS's system curses can't build the terminal version; the tiles
    # build is what runs there anyway. Only cata_test is needed: the full
    # tiles build also compiles GPU shaders, which needs shadercross.
    MAKE_ARGS="${MAKE_ARGS/TILES=0/TILES=1} tests"
fi
if ! command -v ccache >/dev/null 2>&1; then
    echo "note: ccache not found; building without it" >&2
    MAKE_ARGS="${MAKE_ARGS/CCACHE=1/CCACHE=0}"
fi

log() { printf '[bench] %s\n' "$*" >&2; }

# prepare_tree SIDE REF -> prints the tree directory
prepare_tree() {
    local side="$1" ref="$2" tree sha
    if [ -d "$ref" ] && [ -f "$ref/Makefile" ] && [ -d "$ref/tests" ]; then
        tree="$( cd "$ref" && pwd )"
        log "$side: using checkout $tree ($( git -C "$tree" rev-parse --short HEAD 2>/dev/null || echo '?' ))"
    else
        sha="$( git -C "$REPO" rev-parse --verify "$ref^{commit}" )"
        tree="$CACHE/wt-$side"
        if [ ! -d "$tree/.git" ] && [ ! -f "$tree/.git" ]; then
            log "$side: creating worktree $tree at ${sha:0:10}"
            git -C "$REPO" worktree add --detach "$tree" "$sha" >/dev/null
            rm -rf "$tree/obj" "$tree/tests/obj"
        fi
        if [ "$( cat "$tree/.bench_commit" 2>/dev/null || true )" != "$sha" ]; then
            log "$side: checking out ${sha:0:10}; dropping old objects"
            git -C "$tree" checkout --quiet --force --detach "$sha"
            # the .d files list only the precompiled header, so objects built
            # from another commit could survive a header change: start clean
            rm -rf "$tree/obj" "$tree/tests/obj" "$tree/tests/cata_test"
            echo "$sha" > "$tree/.bench_commit"
        fi
        # only the bench scenes and the helpers they link against
        local f
        for f in "$tree"/tests/*_test.cpp; do
            case "$( basename "$f" )" in
                perf_bench_test.cpp) ;;
                *) rm -f "$f" ;;
            esac
        done
    fi
    # same scenes everywhere; touch the .cpp if anything changed (its .d file
    # doesn't list the compat header)
    local changed=0 bf
    for bf in $BENCH_FILES; do
        if [ "$REPO/$bf" != "$tree/$bf" ] && ! cmp -s "$REPO/$bf" "$tree/$bf"; then
            cp "$REPO/$bf" "$tree/$bf"
            changed=1
        fi
    done
    if [ "$changed" = 1 ]; then
        touch "$tree/tests/perf_bench_test.cpp"
    fi
    echo "$tree"
}

build_tree() {
    local side="$1" tree="$2"
    log "$side: building in $tree (log: $CACHE/build-$side.log)"
    # shared cache across worktrees: hash paths relative to the tree
    if ! ( cd "$tree" && CCACHE_BASEDIR="$tree" CCACHE_NOHASHDIR=1 \
           CXXFLAGS="$CXXFLAGS_BENCH" nice make -j"$JOBS" $MAKE_ARGS \
           > "$CACHE/build-$side.log" 2>&1 ); then
        echo "build of $side failed; last lines of $CACHE/build-$side.log:" >&2
        tail -30 "$CACHE/build-$side.log" >&2
        exit 1
    fi
}

describe() {
    local tree="$1"
    git -C "$tree" log -1 --format='%h %s' 2>/dev/null | cut -c1-80
}

BASE_TREE="$( prepare_tree base "$BASE" )"
HEAD_TREE="$( prepare_tree head "${HEAD:-$REPO}" )"
build_tree head "$HEAD_TREE"
build_tree base "$BASE_TREE"
if [ "$BUILD_ONLY" = 1 ]; then
    log "built: $BASE_TREE and $HEAD_TREE"
    exit 0
fi

RUN_DIR="$CACHE/runs/$( date +%Y%m%d-%H%M%S )"
mkdir -p "$RUN_DIR"
log "results: $RUN_DIR"
{
    echo "base_ref=$BASE"
    echo "base_desc=$( describe "$BASE_TREE" )"
    echo "head_ref=${HEAD:-$REPO}"
    echo "head_desc=$( describe "$HEAD_TREE" )"
    echo "reps=$REPS"
    echo "sets=$SETS"
    echo "host=$( uname -sm ), $JOBS cpus"
} > "$RUN_DIR/meta.txt"

# wall time of a command, seconds, written to $2
timed() {
    local out="$1"; shift
    python3 - "$out" "$@" <<'PY'
import subprocess, sys, time
out, cmd = sys.argv[1], sys.argv[2:]
t0 = time.monotonic()
with open(out + '.log', 'w') as log:
    rc = subprocess.call(cmd, stdout=log, stderr=subprocess.STDOUT)
with open(out, 'w') as f:
    f.write('%.3f %d\n' % (time.monotonic() - t0, rc))
PY
}

run_side() {
    local side="$1" tree="$2" rep="$3" set
    for set in $( echo "$SETS" | tr ',' ' ' ); do
        local out="$RUN_DIR/${side}_${set}_${rep}.txt"
        log "rep $rep: $side $set"
        ( cd "$tree" && CATA_BENCH_ONLY="$ONLY" ./tests/cata_test "bench_$set" > "$out" 2>&1 ) || \
            log "  $side $set exited with an error (see $out)"
        if [ "$set" = "load" ] && { [ -z "$ONLY" ] || echo ",$ONLY," | grep -q ',data_load,'; }; then
            ( cd "$tree" && timed "$RUN_DIR/${side}_dataload_${rep}.txt" ./tests/cata_test bench_noop )
        fi
    done
}

rep=1
while [ "$rep" -le "$REPS" ]; do
    # interleaved A B A B: base then head in every rep, so both see the same
    # drift in machine state over the run
    run_side base "$BASE_TREE" "$rep"
    run_side head "$HEAD_TREE" "$rep"
    rep=$(( rep + 1 ))
done

REPORT_ARGS="$RUN_DIR"
[ -n "$JSON_OUT" ] && REPORT_ARGS="$REPORT_ARGS --json $JSON_OUT"
[ -n "$MD_OUT" ] && REPORT_ARGS="$REPORT_ARGS --md $MD_OUT"
# shellcheck disable=SC2086
python3 "$REPO/tools/perf/bench_report.py" $REPORT_ARGS
