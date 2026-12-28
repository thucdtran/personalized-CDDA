#!/usr/bin/env bash
# Run the scripted frame time benchmark once.  See doc/c++/PERF_BENCH.md.
#
#   tools/perf/run_bench.sh <csv> [NAME=VALUE ...]
#
# NAME=VALUE pairs are environment for the game (CATA_BENCH_*, SDL_*), except:
#   OPT_<option>=<value>   game option, e.g. OPT_LIGHTING_MODE=classic
#   WRAP=<command>         command prefix, e.g. WRAP="perf record -g -o out.data"
# BIN picks the executable (default ./cataclysm-tiles).
set -euo pipefail
cd "$(dirname "$0")/../.."
csv=$1
shift
userdir=$(mktemp -d)
trap 'rm -rf "$userdir"' EXIT
mkdir -p "$userdir/config"

declare -A opts=( [TERMINAL_X]=240 [TERMINAL_Y]=67 [TILES]=UltimateCataclysm [AUTOSAVE]=false
                  [LIGHTING_MODE]=smooth [FULLSCREEN]=no [ANIMATIONS]=true [SKIP_VERIFICATION]=true [PIXEL_MINIMAP_BLINK]=0 )
envs=( CATA_PERF_BENCH=1 "CATA_BENCH_CSV=$csv" SDL_RENDER_VSYNC=0 LC_ALL=C.UTF-8 )
wrap=""
for arg in "$@"; do
    case $arg in
        OPT_*) arg=${arg#OPT_}; opts[${arg%%=*}]=${arg#*=} ;;
        WRAP=*) wrap=${arg#WRAP=} ;;
        *) envs+=( "$arg" ) ;;
    esac
done
{
    sep="["
    for name in "${!opts[@]}"; do
        printf '%s{"info":"","default":"","name":"%s","value":"%s"}' "$sep" "$name" "${opts[$name]}"
        sep=","
    done
    printf ']'
} > "$userdir/config/options.json"

run=()
if [[ -z ${DISPLAY:-} ]]; then
    run=( xvfb-run -a -s "-screen 0 1920x1080x24" )
fi
# setarch -R: no address randomization, so pointer seeded sprite choices repeat
# shellcheck disable=SC2086
# a game error waits for a key press that never comes, hence the timeout
timeout "${TIMEOUT:-300}" env "${envs[@]}" "${run[@]}" setarch -R $wrap "${BIN:-./cataclysm-tiles}" --userdir "$userdir/" \
    || { tail -n 30 "$userdir/config/debug.log" >&2; exit 1; }
if [[ -n ${KEEP_LOG:-} ]]; then
    cp "$userdir/config/debug.log" "$KEEP_LOG"
fi
