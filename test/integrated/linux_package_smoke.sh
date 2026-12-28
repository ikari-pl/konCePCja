#!/bin/bash
# Smoke test for a Linux release package on a clean container (run as root).
#
#   linux_package_smoke.sh <koncepcja_*.deb | konCePCja-*.AppImage> <version>
#
# A .deb is installed with apt (so a missing dependency fails here, not on a
# user's machine); an AppImage runs as it is, unpacked by its own runtime
# (APPIMAGE_EXTRACT_AND_RUN: containers have no FUSE). Then, from an empty
# directory so no checkout config can be picked up:
#   1. --version must print <version>;
#   2. the CPC must boot from the packaged ROMs and run BASIC: it prints a
#      line to the printer port, captured in a file, and quits. Once in the
#      GUI build (dummy video and audio driver), once in the -H loop.
# Every check asserts the evidence it expects; a run that printed nothing
# fails. The package contents are asserted too (check_contents below).
set -euo pipefail

pkg=$(readlink -f "$1")
here=$(cd "$(dirname "$0")" && pwd)
version=$2
expected_cfg=""

case "$pkg" in
  *.deb)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends "$pkg"
    exe=(koncepcja)
    expected_cfg=/etc/koncepcja.cfg
    ;;
  *.AppImage)
    [ -x "$pkg" ] || chmod +x "$pkg"
    export APPIMAGE_EXTRACT_AND_RUN=1
    exe=("$pkg")
    ;;
  *)
    echo "linux_package_smoke.sh: not a .deb or an AppImage: $pkg" >&2
    exit 2
    ;;
esac

# check_contents: the package must carry the libraries it needs. The .deb
# ships the vendored SDL3 privately and must not depend on a libjpeg package
# (the soname differs between Debian and Ubuntu; the binary links libjpeg
# statically). The AppImage bundles SDL3 and libcom_err (needed on Debian 13).
# What package_contents.py checks for the macOS and Windows packages, in
# shell: these images have no Python, and nothing is installed before the
# package under test. resources/ and rom/ must hold the files
# tools/runtime_files.txt lists and no others (beads-pfwk).
check_runtime_files() {
  local root=$1 want have
  want=$(grep -v -e '^#' -e '^$' -e '^macos: ' "$here/../../tools/runtime_files.txt" | LC_ALL=C sort)
  have=$(cd "$root" && find resources rom -type f | LC_ALL=C sort)
  if [ "$want" != "$have" ]; then
    diff <(echo "$want") <(echo "$have") >&2 || true
    fail "$root does not hold the files tools/runtime_files.txt lists ('<' missing, '>' not listed)"
  fi
}

check_contents() {
  case "$pkg" in
    *.deb)
      for key in cart_path snap_path dsk_path tape_path sdump_dir; do
        grep -F "$key=~/.local/share/konCePCja/konCePCja/" "$expected_cfg" >/dev/null ||
          fail "$key does not default to user storage"
      done
      # Capture first: with pipefail, "dpkg-deb -c | grep -q" would fail on
      # the SIGPIPE grep -q gives the tar subprocess.
      local listing
      listing=$(dpkg-deb -c "$pkg")
      grep -q 'usr/lib/koncepcja/libSDL3\.so' <<<"$listing" ||
        fail "the .deb does not ship the private SDL3 under /usr/lib/koncepcja"
      if grep -q libjpeg <<<"$(dpkg-deb -f "$pkg" Depends)"; then
        fail "the .deb depends on a libjpeg package (soname differs between Debian and Ubuntu)"
      fi
      local d
      d=$(mktemp -d)
      dpkg-deb -x "$pkg" "$d" || fail "could not unpack the .deb"
      check_runtime_files "$d/usr/share/koncepcja"
      rm -rf "$d"
      ;;
    *.AppImage)
      local d
      d=$(mktemp -d)
      (cd "$d" && env -u APPIMAGE_EXTRACT_AND_RUN "$pkg" --appimage-extract >/dev/null) ||
        fail "could not extract the AppImage"
      test -f "$d/squashfs-root/usr/lib/libSDL3.so.0" ||
        fail "the AppImage does not bundle libSDL3"
      test -f "$d/squashfs-root/usr/lib/libcom_err.so.2" ||
        fail "the AppImage does not bundle libcom_err.so.2 (needed on Debian 13)"
      check_runtime_files "$d/squashfs-root/usr/share/koncepcja"
      rm -rf "$d"
      ;;
  esac
}

work=$(mktemp -d)
cd "$work"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy KONCPC_NO_DIALOGS=1

fail() {
  echo "!! $*" >&2
  [ -f run.log ] && cat run.log >&2
  [ -f run.err ] && cat run.err >&2
  exit 1
}

check_contents

out=$("${exe[@]}" --version 2>&1) || fail "--version exited non-zero: $out"
echo "--version: $out"
case "$out" in
  *"konCePCja v$version"*) ;;
  *) fail "--version does not print 'konCePCja v$version': $out" ;;
esac

# run_basic <label> [extra koncepcja options...]
run_basic() {
  local label=$1
  shift
  rm -f printer.dat run.log run.err
  printf 'Hello, world!\r\n' > expected.dat
  if ! timeout 120 "${exe[@]}" "$@" \
      -O system.printer=1 -O "file.printer_file=$work/printer.dat" \
      -a 'print #8,"Hello, world!"' -a KONCPC_EXIT > run.log 2> run.err; then
    fail "$label: koncepcja exited non-zero"
  fi
  [ -f printer.dat ] || fail "$label: the CPC printed nothing (no printer.dat)"
  cmp -s expected.dat printer.dat ||
    fail "$label: printer output differs: $(od -c printer.dat | head -3)"
  if [ -n "$expected_cfg" ]; then
    # stdout and stderr go to separate files: in one file, the buffered
    # stdout can flush partway through this line and a log line from
    # stderr (another thread) lands in its middle, so grep misses it.
    grep -q "Using configuration file: $expected_cfg" run.log ||
      fail "$label: did not load $expected_cfg"
  fi
  echo "$label: the CPC booted and printed 'Hello, world!'"
}

run_basic "GUI build, dummy drivers"
run_basic "headless (-H)" -H
echo "PASS: $(basename "$pkg") on $(. /etc/os-release && echo "$PRETTY_NAME") ($(uname -m))"
