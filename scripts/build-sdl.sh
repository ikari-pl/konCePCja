#!/usr/bin/env bash
# Builds vendor/SDL, patched, and installs it where the makefile links it from:
# vendor/SDL/install. Arguments go to CMake's configure step. JOBS sets how many
# files compile at once (default: one per core).
set -euo pipefail
cd "$(dirname "$0")/.."
JOBS=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}

scripts/apply-sdl-patches.sh

options=(-DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=ON -DSDL_STATIC=OFF
         -DCMAKE_INSTALL_PREFIX="$PWD/vendor/SDL/install")
case "$(uname -s)" in
  Darwin)
    # The makefile's target: a newer SDL would stop the app from loading on the
    # oldest macOS it claims.
    options+=(-DCMAKE_OSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}") ;;
  Linux)
    # GCC 14 and newer refuse a harmless pointer type in SDL's PipeWire code.
    options+=(-DCMAKE_C_FLAGS="${CFLAGS:-} -Wno-error=incompatible-pointer-types") ;;
esac
cmake -S vendor/SDL -B vendor/SDL/build "${options[@]}" "$@"
cmake --build vendor/SDL/build -j "$JOBS"
cmake --install vendor/SDL/build
