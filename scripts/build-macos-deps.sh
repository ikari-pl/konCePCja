#!/usr/bin/env bash
# Build the image libraries the macOS app links, static and for the oldest
# macOS it supports, into vendor/macos-deps/install (git-ignored).
#
#   scripts/build-macos-deps.sh
#
# Homebrew's libraries are built for the machine that installed them (macOS
# 26 or 27 on a current Mac or CI runner), so a bundle that carries them does
# not load on macOS 13 however old the app's own code says it is. These are
# built here instead, from pinned release tarballs (version + SHA-256, checked
# before anything is unpacked), with MACOSX_DEPLOYMENT_TARGET (default 13.0,
# the makefile's) and linked statically, so the bundle carries no copy at all.
#
# What the app needs, and so what is built:
#   libpng        PNG screenshots and assets (savepng.cpp, host_surface.cpp)
#   libjpeg-turbo MJPEG frames of AVI recording (avi_recorder.cpp, HAS_LIBJPEG)
# Not built: zlib and libcurl come with macOS (/usr/lib); FreeType is not
# linked on macOS at all (ImGui uses its own stb_truetype rasteriser:
# IMGUI_ENABLE_FREETYPE is off), so neither is Brotli, which only FreeType
# loaded.
#
# Everything is built in a staging directory under vendor/ (the same volume),
# and the finished prefix is swapped in with one rename, so an interrupted run
# never leaves half an install where the makefile looks.
#
# Environment:
#   MACOSX_DEPLOYMENT_TARGET  oldest macOS (default 13.0)
#   MACOS_DEPS_ARCH           one architecture (default: this machine's, from
#                             uname -m; CI's runners are arm64). Only one:
#                             libjpeg-turbo's SIMD code needs a build per
#                             architecture joined with lipo, which this script
#                             does not do, so a ';' list is refused.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BASE="$ROOT/vendor/macos-deps"
DEST="$BASE/install"
TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}"
ARCHS="${MACOS_DEPS_ARCH:-$(uname -m)}"
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)

LIBPNG_VERSION=1.6.59
LIBPNG_SHA256=d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389
LIBPNG_URL="https://downloads.sourceforge.net/project/libpng/libpng16/$LIBPNG_VERSION/libpng-$LIBPNG_VERSION.tar.xz"
# Tried when the first fails. The same file (same SHA-256) through
# SourceForge's other download host; the pnggroup/libpng GitHub releases
# carry no tarball, and the libpng.org FTP mirror stopped at 1.6.34.
LIBPNG_MIRROR_URL="https://download.sourceforge.net/libpng/libpng-$LIBPNG_VERSION.tar.xz"

JPEG_VERSION=3.2.2
JPEG_SHA256=6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a
JPEG_URL="https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/$JPEG_VERSION/libjpeg-turbo-$JPEG_VERSION.tar.gz"

[ "$(uname -s)" = Darwin ] || {
  echo "build-macos-deps.sh builds the macOS libraries; on $(uname -s) use the system's" >&2
  exit 1
}
case "$ARCHS" in
*\;* | "")
  echo "build-macos-deps.sh: MACOS_DEPS_ARCH must name one architecture, not '$ARCHS'" >&2
  exit 1
  ;;
esac
command -v cmake >/dev/null || {
  echo "build-macos-deps.sh needs cmake (brew install cmake)" >&2
  exit 1
}

mkdir -p "$BASE"
stage=$(mktemp -d "$BASE/.stage.XXXXXX")
trap 'rm -rf "$stage"' EXIT

# fetch <sha256> <file> <url> [mirror url...]: download from the first URL
# that answers with the right hash; refuse the file if none does.
fetch() {
  local want=$1 out=$2 url got
  shift 2
  for url in "$@"; do
    if curl -fL --retry 5 --retry-delay 5 --retry-all-errors -o "$out" "$url"; then
      got=$(shasum -a 256 "$out" | awk '{ print $1 }')
      [ "$got" = "$want" ] && return 0
      echo "build-macos-deps.sh: $url has SHA-256 $got, expected $want" >&2
    else
      echo "build-macos-deps.sh: could not download $url" >&2
    fi
    rm -f "$out"
  done
  echo "build-macos-deps.sh: no source gave $(basename "$out") with SHA-256 $want" >&2
  exit 1
}

# build <source dir> <cmake args...>: configure, build and install into the
# staged prefix, static only, for $TARGET and $ARCHS.
build() {
  local src=$1
  shift
  cmake -S "$src" -B "$src/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$stage/install" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$TARGET" \
    -DCMAKE_OSX_ARCHITECTURES="$ARCHS" \
    -DCMAKE_C_FLAGS="-mmacosx-version-min=$TARGET" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DBUILD_SHARED_LIBS=OFF \
    "$@"
  cmake --build "$src/build" -j "$JOBS"
  cmake --install "$src/build"
}

export MACOSX_DEPLOYMENT_TARGET="$TARGET"

fetch "$LIBPNG_SHA256" "$stage/libpng.tar.xz" "$LIBPNG_URL" "$LIBPNG_MIRROR_URL"
fetch "$JPEG_SHA256" "$stage/libjpeg-turbo.tar.gz" "$JPEG_URL"
tar -xf "$stage/libpng.tar.xz" -C "$stage"
tar -xf "$stage/libjpeg-turbo.tar.gz" -C "$stage"

# zlib is macOS's own (/usr/lib/libz.1.dylib, in the SDK as libz.tbd).
build "$stage/libpng-$LIBPNG_VERSION" \
  -DPNG_SHARED=OFF -DPNG_STATIC=ON -DPNG_FRAMEWORK=OFF \
  -DPNG_TESTS=OFF -DPNG_TOOLS=OFF
build "$stage/libjpeg-turbo-$JPEG_VERSION" \
  -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF \
  -DWITH_TESTS=OFF

# Only headers and the static libraries are used; nothing may be a dylib.
rm -rf "$stage/install/share" "$stage/install/bin" "$stage/install/lib/cmake" \
  "$stage/install/lib/pkgconfig"
if [ -n "$(find "$stage/install" -name '*.dylib' -print -quit)" ]; then
  echo "build-macos-deps.sh: a shared library was built:" >&2
  find "$stage/install" -name '*.dylib' >&2
  exit 1
fi
printf 'libpng %s\nlibjpeg-turbo %s\ntarget %s\narch %s\n' \
  "$LIBPNG_VERSION" "$JPEG_VERSION" "$TARGET" "$ARCHS" >"$stage/install/VERSIONS"

rm -rf "$DEST"
mv "$stage/install" "$DEST"
echo "macOS libraries (libpng $LIBPNG_VERSION, libjpeg-turbo $JPEG_VERSION; macOS $TARGET, $ARCHS) are in $DEST"
