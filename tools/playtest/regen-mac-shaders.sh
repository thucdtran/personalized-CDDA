#!/usr/bin/env bash
# Regenerate tools/playtest/mac-shaders/ (Metal shaders for the macOS build)
# on Linux, the same way .github/actions/build-sdl3-shaders does in CI:
# SDL 3.4.10 + SDL_shadercross @ 6b06e55c + prebuilt DXC + static SPIRV-Cross,
# then tools/build_shaders.py. Run it after changing anything in data/shaders/.
#
# Needs: git cmake ninja g++ python3 glslangValidator (apt: glslang-tools).
#   tools/playtest/regen-mac-shaders.sh [WORKDIR]   (default: $TMPDIR/cdda-shadercross)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
WORK="$(mkdir -p "${1:-${TMPDIR:-/tmp}/cdda-shadercross}" && cd "${1:-${TMPDIR:-/tmp}/cdda-shadercross}" && pwd)"
SDL_TAG=release-3.4.10
SHADERCROSS_REV=6b06e55c7c5d7e7a09a8a14f76e866dcfad5ab99
PREFIX="${WORK}/prefix"
OUT="${SCRIPT_DIR}/mac-shaders"

for t in git cmake ninja python3 glslangValidator; do
    command -v "$t" >/dev/null || { echo "missing tool: $t" >&2; exit 1; }
done
cd "${WORK}"

if [ ! -f "${PREFIX}/lib/pkgconfig/sdl3.pc" ]; then
    [ -d SDL ] || git clone --depth 1 --branch "${SDL_TAG}" https://github.com/libsdl-org/SDL.git SDL
    # shadercross only needs SDL's core, so skip the windowing/audio backends
    cmake -S SDL -B SDL/build -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
        -DSDL_TESTS=OFF -DSDL_STATIC=OFF -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_UNIX_CONSOLE_BUILD=ON
    cmake --build SDL/build
    cmake --install SDL/build
fi

SC="${WORK}/SDL_shadercross"
if [ ! -x "${SC}/build/shadercross" ]; then
    [ -d "${SC}" ] || git clone --recursive https://github.com/libsdl-org/SDL_shadercross.git "${SC}"
    (
        cd "${SC}"
        git checkout "${SHADERCROSS_REV}"
        git submodule update --init --recursive
        cmake -P build-scripts/download-prebuilt-DirectXShaderCompiler.cmake
        cmake -S external/SPIRV-Cross -B spirv_cross_build -GNinja -DCMAKE_BUILD_TYPE=Release \
            -DSPIRV_CROSS_SHARED=OFF -DSPIRV_CROSS_STATIC=ON -DSPIRV_CROSS_CLI=OFF \
            -DSPIRV_CROSS_ENABLE_TESTS=OFF -DCMAKE_INSTALL_PREFIX="${PREFIX}/spirv"
        cmake --build spirv_cross_build
        cmake --install spirv_cross_build
        cmake -B build -GNinja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=${PREFIX}/spirv;${PREFIX}" \
            -DDirectXShaderCompiler_ROOT="${SC}/external/DirectXShaderCompiler-binaries" \
            -DSDLSHADERCROSS_VENDORED=OFF -DSDLSHADERCROSS_INSTALL=ON -DSDLSHADERCROSS_CLI=ON \
            -DSDLSHADERCROSS_SHARED=OFF -DSDLSHADERCROSS_STATIC=ON -DSDLSHADERCROSS_SPIRVCROSS_SHARED=OFF
        cmake --build build
    )
fi

# Compile in a scratch copy so data/shaders/ in the checkout is untouched.
rm -rf "${WORK}/shaders"
cp -R "${REPO_ROOT}/data/shaders" "${WORK}/shaders"
rm -f "${WORK}/shaders"/*.spv "${WORK}/shaders"/*.dxil "${WORK}/shaders"/*.msl "${WORK}/shaders"/*.stamp
LD_LIBRARY_PATH="${PREFIX}/lib:${SC}/external/DirectXShaderCompiler-binaries/linux/lib" \
SDL_SHADERCROSS="${SC}/build/shadercross" \
    python3 "${REPO_ROOT}/tools/build_shaders.py" --shader-dir "${WORK}/shaders" --formats msl

rm -f "${OUT}"/*.spv "${OUT}"/*.msl
mkdir -p "${OUT}"
cp "${WORK}/shaders"/*.spv "${WORK}/shaders"/*.msl "${OUT}/"
(cd "${REPO_ROOT}/data/shaders" && sha256sum ./*.frag ./*.glsl | sed 's#  \./#  #') > "${OUT}/SOURCES.sha256"
echo "wrote $(find "${OUT}" -name '*.msl' | wc -l) MSL shaders to ${OUT} ($(du -sh "${OUT}" | cut -f1))"
