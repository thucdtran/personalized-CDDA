#!/usr/bin/env bash
# One-command PGO + LTO build (profile-guided + link-time optimization).
#
#   tools/perf/pgo-build.sh                  # instrument, train on perf tests, rebuild optimized
#   tools/perf/pgo-build.sh --train play     # train by playing a few minutes yourself
#   tools/perf/pgo-build.sh --lto-only       # LTO, no profile
#   tools/perf/pgo-build.sh --verify         # also check simulation output is unchanged
#
# Output: ./cataclysm-tiles-pgo or ./cataclysm-pgo (./…-lto with --lto-only), run
# from the repo root like a normal build. Object files go to separate
# pgo-<compiler>-gen-obj/, pgo-<compiler>-obj/ and lto-<compiler>-obj/ dirs, so
# your normal build (obj/, ./cataclysm-tiles) is never touched or rebuilt.
# Profiles go to .pgo/ and are deleted afterwards unless --keep-profile.
#
# macOS: Apple clang (Xcode Command Line Tools) + Homebrew SDL3; tiles by default.
# Linux: gcc (default) or clang (--compiler clang / clang++-18); curses by default.
# Works with bash 3.2 (macOS) and GNU make 3.81+.

set -euo pipefail

usage() {
    cat <<'EOF'
Usage: tools/perf/pgo-build.sh [options] [-- extra make arguments]

  --tiles | --curses      Graphical (default on macOS) or terminal (default on Linux) build.
  --lto-only              Only link-time optimization, no profile (no training).
  --train tests|play      Training run for PGO (default: tests).
                            tests: the instrumented cata_test runs the perf scenes
                                   (burning city, parallel city/fight, crafting menu,
                                   AIM/pickup at 16k, NPC scans, zone sort, item
                                   processing, FOV, monsters) – about 10–20 min.
                            play:  the instrumented game starts; play a few minutes
                                   (load a save, do the slow things), quit normally.
  --compiler C            gcc | clang | clang++-NN | path to clang++  (Linux; macOS
                          always uses Apple clang).
  -j, --jobs N            Parallel jobs (default: all cores).
  --verify                Also build cata_test for the result and check that the
                          [determinism] per-turn digests and [perf_equivalence]
                          tests match the reference build exactly.
  --tests                 Also build the optimized cata_test (for benchmarking).
  --keep-profile          Keep .pgo/<compiler>/ (raw + merged profile) afterwards.
  --mods LIST             With --train tests: run the training scenes with these mods
                          loaded (comma-separated mod ids, as in a world's mods.json,
                          without dda), plus the mod EOC scene. No playing needed;
                          the scenes build the big piles, fires and fights themselves.
  -h, --help              This help.

Extra make arguments after -- are passed to every make call (e.g. -- SOUND=0).
EOF
}

# ---------------------------------------------------------------- options
MODE=pgo
UI=""
TRAIN=tests
COMPILER=""
JOBS=""
VERIFY=0
FINAL_TESTS=0
KEEP=0
TRAIN_MODS=""
EXTRA_MAKE=()
while [ $# -gt 0 ]; do
    case "$1" in
        --tiles) UI=tiles ;;
        --curses) UI=curses ;;
        --lto-only) MODE=lto ;;
        --train) shift; TRAIN="${1:?--train needs tests or play}" ;;
        --compiler) shift; COMPILER="${1:?--compiler needs a value}" ;;
        -j|--jobs) shift; JOBS="${1:?--jobs needs a number}" ;;
        -j*) JOBS="${1#-j}" ;;
        --verify) VERIFY=1; FINAL_TESTS=1 ;;
        --tests) FINAL_TESTS=1 ;;
        --keep-profile) KEEP=1 ;;
        --mods) shift; TRAIN_MODS="${1:?--mods needs a comma-separated list}" ;;
        --mods=*) TRAIN_MODS="${1#--mods=}" ;;
        -h|--help) usage; exit 0 ;;
        --) shift; EXTRA_MAKE=("$@"); break ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done
case "${TRAIN}" in tests|play) ;; *) echo "--train must be tests or play" >&2; exit 2 ;; esac

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "${REPO}"

step() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33mWARNING:\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31mERROR:\033[0m %s\n' "$*" >&2; exit 1; }
now()  { date +%s; }
fmt_secs() { printf '%dm%02ds' $(( $1 / 60 )) $(( $1 % 60 )); }

# ---------------------------------------------------------------- platform
OS="$(uname -s)"
if [ -z "${JOBS}" ]; then
    if [ "${OS}" = Darwin ]; then JOBS="$(sysctl -n hw.ncpu)"; else JOBS="$(nproc)"; fi
fi
if [ -z "${UI}" ]; then
    if [ "${OS}" = Darwin ]; then UI=tiles; else UI=curses; fi
fi

MAKE_VARS=(RELEASE=1 LOCALIZE=0 BACKTRACE=0 CCACHE=0 ASTYLE=0 LINTJSON=0 RUNTESTS=0)
LTO_CXX=""     # compile flags for LTO
LTO_LD=""      # link flags for LTO
if [ "${OS}" = Darwin ]; then
    [ -n "${COMPILER}" ] && [ "${COMPILER}" != clang ] && warn "--compiler ignored on macOS (Apple clang only)"
    command -v clang++ >/dev/null || die "clang++ not found; install the Xcode Command Line Tools: xcode-select --install"
    FAMILY=clang
    CXX_CMD=clang++
    MAKE_VARS+=(NATIVE=osx)
    PROFDATA="$(xcrun -f llvm-profdata 2>/dev/null || true)"
    LTO_CXX="-flto=thin"
    LTO_LD="-flto=thin"
else
    case "${COMPILER:-gcc}" in
        gcc|g++) FAMILY=gcc; CXX_CMD=g++ ;;
        clang) FAMILY=clang; CXX_CMD="$(command -v clang++ || true)" ;;
        *clang*) FAMILY=clang; CXX_CMD="${COMPILER}" ;;
        *) die "--compiler must be gcc, clang, clang++-NN or a path to clang++" ;;
    esac
    if [ -z "${CXX_CMD}" ] || ! command -v "${CXX_CMD}" >/dev/null; then
        die "compiler ${COMPILER:-g++} not found"
    fi
    if [ "${FAMILY}" = clang ]; then
        MAKE_VARS+=("CLANG=${CXX_CMD}")
        # Use the llvm tools from the same LLVM as the compiler (profile
        # format versions must match).
        LLVM_BIN="$(dirname "$(readlink -f "$(command -v "${CXX_CMD}")")")"
        VER="$("${CXX_CMD}" -dumpversion | cut -d. -f1)"
        PROFDATA=""
        for c in "${LLVM_BIN}/llvm-profdata" "llvm-profdata-${VER}" llvm-profdata; do
            if command -v "${c}" >/dev/null 2>&1; then PROFDATA="$(command -v "${c}")"; break; fi
        done
        LLVM_AR=""
        for c in "${LLVM_BIN}/llvm-ar" "llvm-ar-${VER}" llvm-ar; do
            if command -v "${c}" >/dev/null 2>&1; then LLVM_AR="$(command -v "${c}")"; break; fi
        done
        [ -n "${LLVM_AR}" ] || die "llvm-ar not found (needed for the LTO archive cata_test links)"
        command -v ld.lld >/dev/null 2>&1 || die "ld.lld not found (needed for ThinLTO with clang); install lld"
        MAKE_VARS+=("AR=${LLVM_AR}")
        LTO_CXX="-flto=thin"
        LTO_LD="-flto=thin -fuse-ld=lld"
    fi
fi
TAG="${FAMILY}"
if [ "${FAMILY}" = clang ] && [ "${MODE}" = pgo ] && [ -z "${PROFDATA:-}" ]; then
    die "llvm-profdata not found (macOS: comes with the Xcode Command Line Tools; Linux: install llvm)"
fi

# supported FLAG...: true if the compiler accepts all of them (with -Werror)
supported() {
    echo 'int main(){return 0;}' | "${CXX_CMD}" -Werror "$@" -x c++ -fsyntax-only - >/dev/null 2>&1
}

# links_ok "FLAGS": true if a trivial program compiles AND links with FLAGS
# (word-split on purpose). Catches linker-side flags before an hour-long build.
links_ok() {
    local d rc=0
    d="$(mktemp -d "${TMPDIR:-/tmp}/pgo-probe.XXXXXX")"
    echo 'int main(){return 0;}' > "${d}/t.cpp"
    # shellcheck disable=SC2086
    "${CXX_CMD}" -O2 $1 "${d}/t.cpp" -o "${d}/t" >"${d}/log" 2>&1 || rc=1
    [ "${rc}" = 0 ] || PROBE_LOG="$(cat "${d}/log")"
    rm -rf "${d}"
    return "${rc}"
}
PROBE_LOG=""

if [ "${UI}" = tiles ]; then
    MAKE_VARS+=(TILES=1)
    if [ "${OS}" = Darwin ]; then
        if pkg-config --exists sdl3-mixer 2>/dev/null; then MAKE_VARS+=(SOUND=1); else MAKE_VARS+=(SOUND=0); fi
    fi
    BIN_NAME=cataclysm-tiles
else
    MAKE_VARS+=(TILES=0 SOUND=0)
    BIN_NAME=cataclysm
fi
MAKE_VARS+=("-j${JOBS}")
[ "${#EXTRA_MAKE[@]}" -gt 0 ] && MAKE_VARS+=("${EXTRA_MAKE[@]}")

PGO_DIR="${REPO}/.pgo/${TAG}"
GEN=pgo-${TAG}-gen-
USE=pgo-${TAG}-
LTO=lto-${TAG}-
TRAIN_USERDIR="${REPO}/.pgo/train-userdir"

echo "compiler: ${CXX_CMD} ($("${CXX_CMD}" --version | head -1))"
echo "build:    ${UI}, $([ "${MODE}" = pgo ] && echo "PGO (train: ${TRAIN}) + " )LTO, ${JOBS} jobs"

# ---------------------------------------------------------------- macOS shaders
# The tiles build needs Metal shaders; Homebrew has no shadercross, so use the
# prebuilt ones from tools/playtest (see tools/playtest/README-mac.md).
if [ "${OS}" = Darwin ] && [ "${UI}" = tiles ] && ! command -v shadercross >/dev/null 2>&1; then
    SB="${REPO}/tools/playtest/mac-shaders"
    SD="${REPO}/data/shaders"
    if [ -f "${SD}/build-msl.stamp" ] && [ -z "$(find "${SD}" -maxdepth 1 \( -name '*.frag' -o -name '*.glsl' \) -newer "${SD}/build-msl.stamp")" ]; then
        :
    elif [ -d "${SB}" ] && (cd "${SD}" && shasum -a 256 -c --status "${SB}/SOURCES.sha256"); then
        cp "${SB}"/*.spv "${SB}"/*.msl "${SD}/"
        touch "${SD}"/*.spv; touch "${SD}"/*.msl; touch "${SD}/build-msl.stamp"
        echo "installed prebuilt Metal shaders"
    else
        die "Metal shaders are missing or out of date and shadercross is not installed.
See tools/playtest/README-mac.md (Shaders), or use --curses."
    fi
fi

# ---------------------------------------------------------------- build helper
# build PREFIX "CXXFLAGS" "LDFLAGS" WITH_TESTS [extra make args...]
build() {
    local prefix="$1" cxx="$2" ld="$3" tests="$4"; shift 4
    local targets=(version "${prefix}${BIN_NAME}")
    [ "${tests}" = 1 ] && targets+=(tests)
    local t0; t0=$(now)
    echo "+ CXXFLAGS='${cxx}' LDFLAGS='${ld}' make BUILD_PREFIX=${prefix} $* ${MAKE_VARS[*]} ${targets[*]}"
    CXXFLAGS="${cxx}" LDFLAGS="${ld}" make "$@" "BUILD_PREFIX=${prefix}" "${MAKE_VARS[@]}" "${targets[@]}" \
        || die "build failed (prefix ${prefix})"
    echo "built ${prefix}${BIN_NAME} in $(fmt_secs $(( $(now) - t0 )))"
}

# ---------------------------------------------------------------- determinism check
# run_digests CATA_TEST OUTFILE: per-turn world digests of the [determinism] scene
run_digests() {
    local bin="$1" out="$2" ud
    ud="$(mktemp -d "${REPO}/.pgo/verify-ud.XXXXXX")"
    # keep instrumented binaries from writing into the training profile
    LLVM_PROFILE_FILE="${ud}/%p.profraw" GCOV_PREFIX="${ud}/gcov" \
    CATA_DET_OUT="${out}" CATA_DET_TURNS="${CATA_DET_TURNS:-60}" \
        "${bin}" --rng-seed 4242 --user-dir "${ud}/" "[determinism]" >"${out}.log" 2>&1 \
        || { rm -rf "${ud}"; tail -20 "${out}.log" >&2; return 1; }
    rm -rf "${ud}"
}

verify() {
    local final="$1" ref="$2" ud
    step "Verifying: same simulation output as the reference build"
    [ -x "${final}" ] || die "no ${final} to verify"
    if [ -z "${ref}" ] || [ ! -x "${ref}" ]; then
        warn "no reference cata_test (${ref:-none}); only running [perf_equivalence] on the result"
    else
        echo "reference: ${ref}"
        run_digests "${ref}" "${REPO}/.pgo/digests-ref.txt" || die "reference [determinism] run failed"
        run_digests "${final}" "${REPO}/.pgo/digests-final.txt" || die "[determinism] run failed on the optimized build"
        [ -s "${REPO}/.pgo/digests-ref.txt" ] || die "no digests written (CATA_DET_OUT unsupported?)"
        if cmp -s "${REPO}/.pgo/digests-ref.txt" "${REPO}/.pgo/digests-final.txt"; then
            echo "[determinism] digests identical ($(wc -l < "${REPO}/.pgo/digests-ref.txt" | tr -d ' ') lines)"
        else
            diff "${REPO}/.pgo/digests-ref.txt" "${REPO}/.pgo/digests-final.txt" | head -5 >&2
            die "[determinism] digests DIFFER between the reference and optimized builds"
        fi
    fi
    ud="$(mktemp -d "${REPO}/.pgo/verify-ud.XXXXXX")"
    "${final}" --user-dir "${ud}/" "[perf_equivalence]" >"${REPO}/.pgo/perf_equivalence.log" 2>&1 \
        || { rm -rf "${ud}"; tail -30 "${REPO}/.pgo/perf_equivalence.log" >&2; die "[perf_equivalence] failed on the optimized build"; }
    rm -rf "${ud}"
    echo "[perf_equivalence] $(grep -E 'All tests passed|test cases' "${REPO}/.pgo/perf_equivalence.log" | tail -1)"
}

if [ "${FAMILY}" = clang ] && ! links_ok "${LTO_CXX} ${LTO_LD}"; then
    die "a trivial ThinLTO link (${LTO_CXX} ${LTO_LD}) fails with this toolchain:
${PROBE_LOG}"
fi

mkdir -p "${REPO}/.pgo"
T_START=$(now)

# ================================================================ LTO only
if [ "${MODE}" = lto ]; then
    step "LTO build"
    if [ "${FAMILY}" = gcc ]; then
        build "${LTO}" "" "" "${FINAL_TESTS}" LTO=1
    else
        build "${LTO}" "${LTO_CXX}" "${LTO_LD}" "${FINAL_TESTS}"
    fi
    OUT="${BIN_NAME}-lto"
    cp "${LTO}${BIN_NAME}" "${OUT}"
    [ "${VERIFY}" = 1 ] && verify "tests/${LTO}cata_test" "tests/cata_test"
    step "Done in $(fmt_secs $(( $(now) - T_START )))"
    echo "Run from the repo root:  ./${OUT}"
    exit 0
fi

# ================================================================ PGO + LTO
NEED_GEN_TESTS=0
[ "${TRAIN}" = tests ] && NEED_GEN_TESTS=1
[ "${VERIFY}" = 1 ] && NEED_GEN_TESTS=1

if [ "${FAMILY}" = clang ]; then
    GEN_CXX="-fprofile-instr-generate"
    GEN_LD="-fprofile-instr-generate"
else
    # -fprofile-update=prefer-atomic: the parallel turn code updates counters
    # from several threads.
    GEN_CXX="-fprofile-generate=${PGO_DIR}/gcda -fprofile-update=prefer-atomic"
    GEN_LD="${GEN_CXX}"
fi

if ! links_ok "${GEN_CXX} ${GEN_LD}"; then
    if [ "${FAMILY}" = clang ] && echo "${PROBE_LOG}" | grep -q "clang_rt.profile"; then
        die "clang's profiling runtime is not installed (libclang_rt.profile).
Debian/Ubuntu: sudo apt install libclang-rt-${VER:-18}-dev
${PROBE_LOG}"
    fi
    die "a trivial instrumented link (${GEN_CXX} ${GEN_LD}) fails:
${PROBE_LOG}"
fi

step "1/4 Instrumented build"
T0=$(now)
build "${GEN}" "${GEN_CXX}" "${GEN_LD}" "${NEED_GEN_TESTS}"
T_GEN=$(( $(now) - T0 ))

step "2/4 Training (${TRAIN})"
rm -rf "${PGO_DIR}/raw" "${PGO_DIR}/gcda" "${TRAIN_USERDIR}"
mkdir -p "${PGO_DIR}/raw" "${PGO_DIR}/gcda" "${TRAIN_USERDIR}"
export LLVM_PROFILE_FILE="${PGO_DIR}/raw/%p-%m.profraw"
T0=$(now)
if [ "${TRAIN}" = tests ]; then
    # Scene sizes trimmed where the defaults only add more of the same work.
    TRAIN_RUNS=(
        "CATA_DET_TURNS=60|[determinism]"
        "CATA_PERF_CITY_SIZES=4,8 CATA_PERF_CITY_WARMUP=20 CATA_PERF_CITY_TURNS=15|perf_fields_city"
        "|perf_parallel_city_turn"
        "|perf_parallel_fight_turn"
        "|perf_crafting_menu_ops"
        "|perf_aim_scaling"
        "|perf_pickup_scaling"
        "|perf_npc_craft_cache_scaling"
        "|perf_zone_sort_scaling"
        "|perf_item_processing_base"
        "|perf_item_processing_carried"
        "|perf_fov_fields_turn"
        "|perf_monster_scaling"
        "|perf_curses_hit_frame"
    )
    MOD_ARGS=()
    if [ -n "${TRAIN_MODS}" ]; then
        MOD_ARGS=("--mods=${TRAIN_MODS}")
        # the mods' own scripted events, as they run while you play
        TRAIN_RUNS+=("|bench_eoc")
        echo "  training with mods: ${TRAIN_MODS}"
    fi
    for run in "${TRAIN_RUNS[@]}"; do
        envs="${run%%|*}"; filter="${run#*|}"
        t1=$(now)
        printf '  %-32s ' "${filter}"
        # shellcheck disable=SC2086 # envs is a list of VAR=value words
        if env ${envs} "tests/${GEN}cata_test" --user-dir "${TRAIN_USERDIR}/" ${MOD_ARGS[@]+"${MOD_ARGS[@]}"} "${filter}" \
                >"${PGO_DIR}/train-$(echo "${filter}" | tr -c 'A-Za-z0-9_\n' _).log" 2>&1; then
            echo "ok   $(fmt_secs $(( $(now) - t1 )))"
        else
            echo "FAILED (still used; see ${PGO_DIR}/train-*.log)"
        fi
    done
else
    echo "Starting the instrumented game. It runs slower than normal; that's expected."
    echo "Load a world (saves live in ./save here, copy one in first if you like),"
    echo "do the things that are slow for you for a few minutes, then quit normally"
    echo "from the game's menu (a crash or force-quit writes no profile)."
    "./${GEN}${BIN_NAME}" || warn "game exited with status $?"
fi
T_TRAIN=$(( $(now) - T0 ))
unset LLVM_PROFILE_FILE

step "3/4 Merging the profile"
if [ "${FAMILY}" = clang ]; then
    ls "${PGO_DIR}"/raw/*.profraw >/dev/null 2>&1 || die "no .profraw files were written; training produced no profile"
    "${PROFDATA}" merge -o "${PGO_DIR}/merged.profdata" "${PGO_DIR}"/raw/*.profraw
    echo "$(find "${PGO_DIR}/raw" -name '*.profraw' | wc -l | tr -d ' ') raw profiles -> ${PGO_DIR}/merged.profdata ($(du -h "${PGO_DIR}/merged.profdata" | cut -f1))"
    USE_CXX="-fprofile-instr-use=${PGO_DIR}/merged.profdata"
    for w in -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-profile-instr-missing; do
        supported "${w}" && USE_CXX="${USE_CXX} ${w}"
    done
    USE_CXX="${USE_CXX} ${LTO_CXX}"
    USE_LD="${LTO_LD}"
    # Code the training never reached counts as cold; don't optimize it for
    # size (the drawing code is also kept out of the profile, see
    # tools/perf/pgo-noprofile.mk).
    if supported -mllvm -pgso=false; then
        USE_CXX="${USE_CXX} -mllvm -pgso=false"
        # tests/Makefile links with CXXFLAGS; clang calls -mllvm unused there
        supported -Wno-unused-command-line-argument && USE_CXX="${USE_CXX} -Wno-unused-command-line-argument"
        # ThinLTO codegen runs in the linker, so it needs the option too
        if links_ok "${LTO_CXX} ${LTO_LD} -Wl,-mllvm,-pgso=false"; then
            USE_LD="${USE_LD} -Wl,-mllvm,-pgso=false"
        else
            echo "note: the linker does not take -mllvm -pgso=false; using it at compile time only"
        fi
    fi
    USE_MAKE=()
else
    # gcc names .gcda files after the object path: map gen-obj -> use-obj.
    n=0
    while IFS= read -r f; do
        nf="$(dirname "${f}")/$(basename "${f}" | sed "s/#${GEN}obj#/#${USE}obj#/")"
        [ "${f}" = "${nf}" ] || { mv "${f}" "${nf}"; n=$((n + 1)); }
    done < <(find "${PGO_DIR}/gcda" -name '*.gcda')
    [ "${n}" -gt 0 ] || die "no .gcda profile files were written; training produced no profile"
    echo "${n} .gcda files mapped to ${USE}obj"
    USE_CXX="-fprofile-use=${PGO_DIR}/gcda -fprofile-partial-training -Wno-missing-profile -Wno-error=coverage-mismatch"
    USE_LD="${USE_CXX}"
    USE_MAKE=(LTO=1)
fi

step "4/4 Optimized build (profile + LTO)"
# Everything depends on the new profile: rebuild from scratch.
rm -rf "${USE}obj" "tests/${USE}obj"
NOPROF=()
[ "${TRAIN}" = play ] && NOPROF=("PGO_NO_PROFILE_SRCS=")
T0=$(now)
build "${USE}" "${USE_CXX}" "${USE_LD}" "${FINAL_TESTS}" -f Makefile -f tools/perf/pgo-noprofile.mk \
    ${USE_MAKE[@]+"${USE_MAKE[@]}"} ${NOPROF[@]+"${NOPROF[@]}"}
T_USE=$(( $(now) - T0 ))

OUT="${BIN_NAME}-pgo"
cp "${USE}${BIN_NAME}" "${OUT}"

[ "${VERIFY}" = 1 ] && verify "tests/${USE}cata_test" "tests/${GEN}cata_test"

if [ "${KEEP}" = 0 ]; then
    rm -rf "${PGO_DIR}" "${TRAIN_USERDIR}"
else
    echo "profile kept in ${PGO_DIR}"
fi

step "Done in $(fmt_secs $(( $(now) - T_START )))"
echo "instrumented build $(fmt_secs "${T_GEN}"), training $(fmt_secs "${T_TRAIN}"), optimized build $(fmt_secs "${T_USE}")"
echo "Run from the repo root:  ./${OUT}"
