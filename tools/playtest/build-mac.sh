#!/usr/bin/env bash
# Build a play-testable Cataclysm-playtest.app from this checkout on macOS.
#
#   tools/playtest/build-mac.sh                # tiles + sound (if deps install)
#   tools/playtest/build-mac.sh --no-sound     # tiles, no sound
#   tools/playtest/build-mac.sh --curses       # terminal build, no graphics
#
# Safe to re-run: only changed sources are recompiled. Everything stays inside
# this clone; nothing outside it is written except Homebrew packages and the
# separate play-test user folder (created on first launch).
#
# Run with --help for all options. macOS Terminal ships bash 3.2, so this
# script avoids bash 4 features on purpose.

set -euo pipefail

# ---------------------------------------------------------------- defaults
CURSES=0
SOUND=1
JOBS=""
DRY_RUN=0
NO_SHADERS=0
OFFICIAL_APP=""
PLAYTEST_USERDIR="${HOME}/Library/Application Support/Cataclysm-playtest/"
SHARED_USERDIR=0

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
SHADER_BUNDLE="${SCRIPT_DIR}/mac-shaders"
SHADER_DIR="${REPO_ROOT}/data/shaders"
SHADER_STAMP="${SHADER_DIR}/build-msl.stamp"
OUT_APP="${REPO_ROOT}/Cataclysm-playtest.app"
OFFICIAL_USERDIR="${HOME}/Library/Application Support/Cataclysm/"

usage() {
    cat <<EOF
Usage: tools/playtest/build-mac.sh [options]

  --curses              Terminal (ncurses) build instead of the graphical app.
                        Needs no shaders and no SDL. Produces ./cataclysm.
  --no-sound            Graphical build without sound (SOUND=0).
  --userdir DIR         Folder the built app keeps saves/config in.
                        Default: ~/Library/Application Support/Cataclysm-playtest/
  --shared-userdir      Use the SAME folder as the official app
                        (~/Library/Application Support/Cataclysm/). Not recommended.
  --official-app PATH   Your official Cataclysm.app, to copy tilesets and
                        soundpacks from (read only). Default: looks in
                        /Applications and ~/Applications.
  --no-shaders          Do not install the bundled Metal shaders. The game falls
                        back to its baked-sprite path (same as running with
                        CATA_DISABLE_SPRITE_SHADERS=1). Use if the shader check fails.
  -j, --jobs N          Parallel compile jobs (default: number of CPU cores).
  --dry-run             Print what would run (brew, make) without running it.
  -h, --help            This help.
EOF
}

# ---------------------------------------------------------------- args
while [ $# -gt 0 ]; do
    case "$1" in
        --curses) CURSES=1 ;;
        --no-sound) SOUND=0 ;;
        --userdir) shift; PLAYTEST_USERDIR="${1:?--userdir needs a folder}" ;;
        --shared-userdir) SHARED_USERDIR=1 ;;
        --official-app) shift; OFFICIAL_APP="${1:?--official-app needs a path}" ;;
        --no-shaders) NO_SHADERS=1 ;;
        -j|--jobs) shift; JOBS="${1:?--jobs needs a number}" ;;
        --dry-run) DRY_RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

if [ "${SHARED_USERDIR}" = 1 ]; then
    PLAYTEST_USERDIR="${OFFICIAL_USERDIR}"
fi
case "${PLAYTEST_USERDIR}" in */) ;; *) PLAYTEST_USERDIR="${PLAYTEST_USERDIR}/" ;; esac

# ---------------------------------------------------------------- helpers
bold() { printf '\033[1m%s\033[0m\n' "$*"; }
step() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33mWARNING:\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31mERROR:\033[0m %s\n' "$*" >&2; exit 1; }

# run CMD...: execute, or just print under --dry-run
run() {
    if [ "${DRY_RUN}" = 1 ]; then
        printf '[dry-run]'; printf ' %q' "$@"; printf '\n'
    else
        "$@"
    fi
}

sha256_check() {
    # sha256_check MANIFEST: verify files listed in MANIFEST, relative to cwd
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 -c --status "$1"
    else
        sha256sum -c --status "$1"
    fi
}

# ---------------------------------------------------------------- platform
IS_MAC=0
[ "$(uname -s)" = Darwin ] && IS_MAC=1
if [ "${IS_MAC}" = 0 ] && [ "${DRY_RUN}" = 0 ]; then
    die "This script builds the macOS app and must run on a Mac (use --dry-run to inspect it elsewhere)."
fi

if [ -z "${JOBS}" ]; then
    if [ "${IS_MAC}" = 1 ]; then JOBS="$(sysctl -n hw.ncpu)"; else JOBS="$(nproc 2>/dev/null || echo 4)"; fi
fi

cd "${REPO_ROOT}"
bold "Cataclysm play-test build"
echo "  checkout : ${REPO_ROOT}"
echo "  branch   : $(git rev-parse --abbrev-ref HEAD 2>/dev/null || echo '?') @ $(git rev-parse --short HEAD 2>/dev/null || echo '?')"
if [ "${CURSES}" = 1 ]; then echo "  build    : terminal (curses)"; else echo "  build    : graphical app, sound=${SOUND}"; fi
echo "  jobs     : ${JOBS}"
echo "  userdir  : ${PLAYTEST_USERDIR}"

# ---------------------------------------------------------------- 1. Xcode CLT
step "Checking Xcode Command Line Tools"
if [ "${IS_MAC}" = 1 ]; then
    if ! xcode-select -p >/dev/null 2>&1 || ! command -v clang++ >/dev/null 2>&1; then
        echo "The Xcode Command Line Tools (compiler, make, git) are not installed."
        echo "Install them with:"
        echo
        echo "    xcode-select --install"
        echo
        echo "then re-run this script."
        exit 1
    fi
    echo "ok: $(xcode-select -p)"
else
    echo "skipped (not macOS, dry run)"
fi

# ---------------------------------------------------------------- 2. Homebrew
BREW=""
if [ "${CURSES}" = 0 ]; then
    step "Checking Homebrew"
    for candidate in "$(command -v brew 2>/dev/null || true)" /opt/homebrew/bin/brew /usr/local/bin/brew; do
        if [ -n "${candidate}" ] && [ -x "${candidate}" ]; then BREW="${candidate}"; break; fi
    done
    if [ -z "${BREW}" ]; then
        if [ "${DRY_RUN}" = 1 ]; then
            BREW=brew; echo "not found (dry run continues)"
        else
            echo "Homebrew is not installed. It provides SDL3 and the other libraries."
            echo "Install it from https://brew.sh (one command, it explains what it does),"
            echo "follow its 'Next steps' to add brew to your PATH, then re-run this script."
            exit 1
        fi
    else
        # Make brew's pkg-config and libraries visible to make in this shell.
        eval "$("${BREW}" shellenv)"
        echo "ok: ${BREW}"
    fi

    # brew_ensure PKG...: install the ones not yet installed. Returns non-zero
    # if any install fails.
    brew_ensure() {
        local missing=() p
        for p in "$@"; do
            if ! "${BREW}" list --versions "${p}" >/dev/null 2>&1; then missing+=("${p}"); fi
        done
        if [ "${#missing[@]}" -eq 0 ]; then
            echo "already installed: $*"
            return 0
        fi
        run env HOMEBREW_NO_INSTALL_CLEANUP=1 "${BREW}" install "${missing[@]}"
    }

    step "Installing build dependencies with Homebrew"
    brew_ensure pkgconf freetype glslang sdl3 sdl3_image sdl3_ttf dylibbundler \
        || die "brew install failed (see above). Try 'brew update' and re-run."

    if [ "${SOUND}" = 1 ]; then
        step "Installing sound dependencies"
        if ! brew_ensure sdl3_mixer libvorbis libogg; then
            warn "Sound libraries did not install; building without sound (SOUND=0)."
            SOUND=0
        fi
    fi

    if [ "${DRY_RUN}" = 0 ]; then
        step "Checking SDL3 version"
        command -v pkg-config >/dev/null 2>&1 || die "pkg-config not found after installing pkgconf."
        SDL_VER="$(pkg-config --modversion sdl3 2>/dev/null || echo none)"
        echo "SDL3 ${SDL_VER}"
        pkg-config --atleast-version=3.4.0 sdl3 \
            || die "SDL3 >= 3.4.0 is required (found ${SDL_VER}). Run 'brew update && brew upgrade sdl3' and re-run."
        for pc in sdl3-image sdl3-ttf; do
            pkg-config --exists "${pc}" || die "pkg-config cannot find ${pc}; is Homebrew's ${pc/-/_} installed?"
        done
        if [ "${SOUND}" = 1 ] && ! pkg-config --exists sdl3-mixer; then
            warn "pkg-config cannot find sdl3-mixer; building without sound."
            SOUND=0
        fi
    fi
fi

# ---------------------------------------------------------------- 3. shaders
# The macOS tiles build needs Metal (MSL) shaders. Making them requires
# SDL_shadercross, which Homebrew does not package, so prebuilt copies live in
# tools/playtest/mac-shaders/ (made on Linux exactly like the release CI does).
# We copy them into data/shaders/ and order the mtimes so that neither make
# nor tools/build_shaders.py thinks anything needs rebuilding.
install_shaders() {
    local f base changed=0
    for f in "${SHADER_BUNDLE}"/*.spv "${SHADER_BUNDLE}"/*.msl; do
        base="$(basename "${f}")"
        if ! cmp -s "${f}" "${SHADER_DIR}/${base}"; then changed=1; fi
    done
    if [ "${changed}" = 0 ] && [ -f "${SHADER_STAMP}" ] && [ -z "$(find "${SHADER_DIR}" -maxdepth 1 \( -name '*.frag' -o -name '*.vert' -o -name '*.glsl' \) -newer "${SHADER_STAMP}")" ] \
        && [ ! "${REPO_ROOT}/tools/build_shaders.py" -nt "${SHADER_STAMP}" ]; then
        echo "prebuilt shaders already in place"
        return 0
    fi
    cp "${SHADER_BUNDLE}"/*.spv "${SHADER_BUNDLE}"/*.msl "${SHADER_DIR}/"
    # Order matters: build_shaders.py rebuilds when .spv is older than its
    # source, or .msl older than its .spv; make rebuilds when the stamp is
    # older than a source. So: sources < .spv < .msl < stamp.
    touch "${SHADER_DIR}"/*.spv
    touch "${SHADER_DIR}"/*.msl
    touch "${SHADER_STAMP}"
    echo "installed $(find "${SHADER_BUNDLE}" -name '*.msl' | wc -l | tr -d ' ') prebuilt Metal shaders"
}

skip_shaders() {
    # Remove any stale prebuilt artifacts and mark the shader step done, so
    # make does not try to run shadercross. The game then logs that it cannot
    # read the shader files and draws with baked sprites instead.
    rm -f "${SHADER_DIR}"/*.spv "${SHADER_DIR}"/*.msl "${SHADER_DIR}"/*.dxil
    touch "${SHADER_STAMP}"
    warn "No Metal shaders installed: the game will draw with its baked-sprite fallback."
}

if [ "${CURSES}" = 0 ]; then
    step "Preparing Metal shaders"
    if [ "${NO_SHADERS}" = 1 ]; then
        skip_shaders
    elif (cd "${SHADER_DIR}" && sha256_check "${SHADER_BUNDLE}/SOURCES.sha256") \
        && [ -z "$(find "${SHADER_DIR}" -maxdepth 1 \( -name '*.frag' -o -name '*.vert' \) -print \
                  | while read -r s; do b="$(basename "$s")"; [ -f "${SHADER_BUNDLE}/${b}.msl" ] || echo "$b"; done)" ]; then
        install_shaders
    elif command -v shadercross >/dev/null 2>&1 || [ -n "${SDL_SHADERCROSS:-}" ]; then
        echo "shader sources differ from the bundle, but shadercross is available: make will rebuild them"
    else
        die "The shader sources in data/shaders/ changed since tools/playtest/mac-shaders/ was generated,
so the bundled Metal shaders may not match this code.
Either regenerate them on Linux (tools/playtest/regen-mac-shaders.sh) and pull,
or re-run with --no-shaders to build with the baked-sprite fallback."
    fi
fi

# ---------------------------------------------------------------- 4. build
MAKE_ARGS=(NATIVE=osx RELEASE=1 LOCALIZE=0 USE_HOME_DIR=1 BACKTRACE=0 PCH=0 "-j${JOBS}")
if [ "${CURSES}" = 1 ]; then
    MAKE_ARGS+=(TILES=0 SOUND=0)
    step "Building terminal version (this takes a while the first time)"
    START=$(date +%s)
    run make "${MAKE_ARGS[@]}" version cataclysm
else
    MAKE_ARGS+=(TILES=1 "SOUND=${SOUND}")
    step "Building Cataclysm.app (this takes a while the first time)"
    START=$(date +%s)
    # 'make app' always deletes and re-assembles ./Cataclysm.app (cheap); only
    # changed sources are recompiled.
    run make "${MAKE_ARGS[@]}" app
fi
END=$(date +%s)
[ "${DRY_RUN}" = 1 ] || echo "build finished in $(( (END - START) / 60 )) min $(( (END - START) % 60 )) s"

# ---------------------------------------------------------------- 5. curses: done
if [ "${CURSES}" = 1 ]; then
    step "Done"
    echo "Terminal build: ${REPO_ROOT}/cataclysm"
    echo
    echo "Play (on a copy of your saves, see README-mac.md):"
    printf '    cd %q && ./cataclysm --userdir %q\n' "${REPO_ROOT}" "${PLAYTEST_USERDIR}"
    if [ "${PLAYTEST_USERDIR}" = "${OFFICIAL_USERDIR}" ]; then
        warn "This uses the same save folder as your official game."
    fi
    exit 0
fi

# ---------------------------------------------------------------- 6. package
step "Packaging Cataclysm-playtest.app"
if [ "${DRY_RUN}" = 1 ]; then
    echo "[dry-run] would rename ./Cataclysm.app to ./Cataclysm-playtest.app, patch its launcher, copy tilesets"
    exit 0
fi
[ -d "${REPO_ROOT}/Cataclysm.app" ] || die "make app finished but ./Cataclysm.app is missing."
rm -rf "${OUT_APP}"
mv "${REPO_ROOT}/Cataclysm.app" "${OUT_APP}"
RES="${OUT_APP}/Contents/Resources"

# Own name and bundle id, so macOS never confuses it with the official app.
plutil -replace CFBundleName -string "Cataclysm Playtest" "${OUT_APP}/Contents/Info.plist"
plutil -replace CFBundleIdentifier -string "local.cataclysm.playtest" "${OUT_APP}/Contents/Info.plist"

# Launcher: always pass --userdir so double-clicking never touches the
# official save folder (unless --shared-userdir was asked for).
cat > "${OUT_APP}/Contents/MacOS/Cataclysm.sh" <<EOF
#!/bin/sh
# Generated by tools/playtest/build-mac.sh
cd "\$(dirname "\$0")/../Resources/" || exit 1
USERDIR="\${CATA_PLAYTEST_USERDIR:-$(printf '%s' "${PLAYTEST_USERDIR}" | sed 's/["$`\\]/\\&/g')}"
mkdir -p "\$USERDIR"
exec ./cataclysm-tiles --userdir "\$USERDIR" "\$@"
EOF
chmod +x "${OUT_APP}/Contents/MacOS/Cataclysm.sh"

# Tilesets and soundpacks: release builds download them in CI; a source build
# only has the ASCII tileset. Copy them (read only) from the official app.
if [ -z "${OFFICIAL_APP}" ]; then
    for candidate in /Applications/Cataclysm.app "${HOME}/Applications/Cataclysm.app"; do
        if [ -d "${candidate}/Contents/Resources/gfx" ]; then OFFICIAL_APP="${candidate}"; break; fi
    done
fi
if [ -n "${OFFICIAL_APP}" ] && [ -d "${OFFICIAL_APP}/Contents/Resources/gfx" ]; then
    [ "$(cd "${OFFICIAL_APP}" && pwd -P)" != "$(cd "${OUT_APP}" && pwd -P)" ] || die "--official-app points at the play-test app itself."
    copied=0
    for ts in "${OFFICIAL_APP}/Contents/Resources/gfx"/*/; do
        name="$(basename "${ts}")"
        if [ ! -e "${RES}/gfx/${name}" ]; then cp -R "${ts%/}" "${RES}/gfx/${name}"; copied=$((copied + 1)); fi
    done
    echo "copied ${copied} tilesets from ${OFFICIAL_APP} (read only)"
    if [ "${SOUND}" = 1 ] && [ -d "${OFFICIAL_APP}/Contents/Resources/data/sound" ]; then
        copied=0
        for sp in "${OFFICIAL_APP}/Contents/Resources/data/sound"/*/; do
            name="$(basename "${sp}")"
            if [ ! -e "${RES}/data/sound/${name}" ]; then cp -R "${sp%/}" "${RES}/data/sound/${name}"; copied=$((copied + 1)); fi
        done
        echo "copied ${copied} soundpacks from ${OFFICIAL_APP} (read only)"
    fi
else
    warn "Official Cataclysm.app not found in /Applications; only the ASCII tileset is included.
         Re-run with --official-app /path/to/Cataclysm.app to copy your tilesets.
         (Tilesets you installed into your user folder's gfx/ also work, see README-mac.md.)"
fi

# ---------------------------------------------------------------- 7. report
step "Done"
echo "App: ${OUT_APP}"
echo
echo "Launch it (either works):"
printf '    open %q\n' "${OUT_APP}"
echo "    tools/playtest/run-mac.sh            # same, plus perf env vars / --copy-world"
echo
echo "Saves/config for this build live in:"
echo "    ${PLAYTEST_USERDIR}"
if [ "${PLAYTEST_USERDIR}" = "${OFFICIAL_USERDIR}" ]; then
    warn "That is the SAME folder your official Cataclysm.app uses. Back it up first:
         cp -R ~/Library/Application\\ Support/Cataclysm ~/Desktop/Cataclysm-backup"
else
    echo "(separate from your official game's ~/Library/Application Support/Cataclysm/)"
    echo "Copy a world in first:  tools/playtest/run-mac.sh --copy-world \"<World name>\""
fi
echo
echo "Do not drag this app into /Applications; run it from here."
