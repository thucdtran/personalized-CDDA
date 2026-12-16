#!/usr/bin/env bash
# Launch the play-test build on a separate user folder, optionally copying a
# world from your official game first.
#
#   tools/playtest/run-mac.sh                         # just play
#   tools/playtest/run-mac.sh --list-worlds           # worlds in the official folder
#   tools/playtest/run-mac.sh --copy-world "Bonesville"
#   CATA_PERF_STALL_MS=250 tools/playtest/run-mac.sh  # log slow turns
#   tools/playtest/run-mac.sh -- --record             # extra game arguments after --
#
# Your official folder (~/Library/Application Support/Cataclysm/) is only ever
# read, never written.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
APP="${REPO_ROOT}/Cataclysm-playtest.app"
OFFICIAL="${HOME}/Library/Application Support/Cataclysm"
USERDIR="${CATA_PLAYTEST_USERDIR:-${HOME}/Library/Application Support/Cataclysm-playtest}"
COPY_WORLDS=()
LIST=0
CURSES=0
FORCE=0
NO_LAUNCH=0

usage() {
    sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    cat <<EOF

Options:
  --copy-world NAME   Copy save/NAME from the official folder into the play-test
                      folder (refuses to overwrite unless --force). Repeatable.
  --list-worlds       List worlds in the official and play-test folders.
  --userdir DIR       Play-test folder (default: ${USERDIR}).
  --curses            Run the terminal build (./cataclysm) instead of the app.
  --force             Let --copy-world replace an existing play-test copy.
  --no-launch         Only do the copying.
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --copy-world) shift; COPY_WORLDS+=("${1:?--copy-world needs a world name}") ;;
        --list-worlds) LIST=1 ;;
        --userdir) shift; USERDIR="${1:?--userdir needs a folder}" ;;
        --curses) CURSES=1 ;;
        --force) FORCE=1 ;;
        --no-launch) NO_LAUNCH=1 ;;
        -h|--help) usage; exit 0 ;;
        --) shift; break ;;
        *) echo "Unknown option: $1 (game arguments go after --)" >&2; exit 2 ;;
    esac
    shift
done
USERDIR="${USERDIR%/}"

same_dir() { [ -d "$1" ] && [ -d "$2" ] && [ "$(cd "$1" && pwd -P)" = "$(cd "$2" && pwd -P)" ]; }

if [ "${LIST}" = 1 ]; then
    for d in "${OFFICIAL}" "${USERDIR}"; do
        echo "Worlds in ${d}/save:"
        found=0
        for w in "${d}/save"/*/; do
            [ -d "${w}" ] || continue
            echo "    $(basename "${w}")"; found=1
        done
        [ "${found}" = 1 ] || echo "    (none)"
    done
    exit 0
fi

mkdir -p "${USERDIR}"
if same_dir "${USERDIR}" "${OFFICIAL}"; then
    echo "WARNING: the play-test folder IS your official folder; saves are shared." >&2
fi

# First run: bring over settings, keybindings and user-installed content so the
# play-test build looks and plays like your normal game. Copies, never links.
if [ -d "${OFFICIAL}" ] && ! same_dir "${USERDIR}" "${OFFICIAL}"; then
    for sub in config gfx sound mods font templates; do
        if [ -d "${OFFICIAL}/${sub}" ] && [ ! -e "${USERDIR}/${sub}" ]; then
            echo "copying ${sub}/ from your official folder (first run only)"
            cp -R "${OFFICIAL}/${sub}" "${USERDIR}/${sub}"
            # do not inherit the official game's perf logs / debug logs
            [ "${sub}" = config ] && rm -rf "${USERDIR}/config/perf" "${USERDIR}/config/debug.log"*
        fi
    done
fi

for w in ${COPY_WORLDS[@]+"${COPY_WORLDS[@]}"}; do
    src="${OFFICIAL}/save/${w}"
    dst="${USERDIR}/save/${w}"
    [ -d "${src}" ] || { echo "No world named '${w}' in ${OFFICIAL}/save (see --list-worlds)" >&2; exit 1; }
    if [ -e "${dst}" ]; then
        if [ "${FORCE}" = 1 ]; then
            echo "replacing play-test copy of '${w}'"
            rm -rf "${dst}"
        else
            echo "'${w}' already exists in the play-test folder; keeping it (use --force to replace)."
            continue
        fi
    fi
    mkdir -p "${USERDIR}/save"
    echo "copying world '${w}' ($(du -sh "${src}" | cut -f1)) ..."
    cp -R "${src}" "${dst}"
done

[ "${NO_LAUNCH}" = 1 ] && exit 0

echo "user folder: ${USERDIR}/   (perf logs: ${USERDIR}/config/perf/)"
if [ "${CURSES}" = 1 ]; then
    [ -x "${REPO_ROOT}/cataclysm" ] || { echo "No ./cataclysm; run tools/playtest/build-mac.sh --curses first." >&2; exit 1; }
    cd "${REPO_ROOT}"
    exec ./cataclysm --userdir "${USERDIR}/" "$@"
fi
[ -d "${APP}" ] || { echo "No ${APP}; run tools/playtest/build-mac.sh first." >&2; exit 1; }
cd "${APP}/Contents/Resources"
exec ./cataclysm-tiles --userdir "${USERDIR}/" "$@"
