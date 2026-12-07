#!/bin/bash
# Smoke test for the macOS disk image (beads-7f0u, GitHub #166).
#
#   macos_package_smoke.sh <konCePCja.dmg> <version>
#
# Does what a user does: mounts the image, copies konCePCja.app out of it, and
# starts the copy. The checks are test/integrated/package_smoke.py's
# (--version, then boot and run BASIC, with a window on dummy drivers and in
# the -H loop).
#
# KONCPC_SMOKE_HIDE_HOMEBREW=1 (CI sets it) renames Homebrew's directory away
# for the duration and puts it back after, whatever happens. The machine that
# builds the image has the libraries the build linked against, so the app
# would start there even if it had not brought its own: v6.6.0 and v6.7.0
# shipped that way. With Homebrew gone, a library the bundle forgot is
# missing here as it is on a user's Mac. Needs sudo, so never set it on your
# own machine.
set -euo pipefail

[ $# -eq 2 ] || {
  echo "usage: $0 <konCePCja.dmg> <version>" >&2
  exit 2
}
dmg=$1
version=$2
here=$(cd "$(dirname "$0")" && pwd)
# macOS's own Python: Homebrew's goes away with Homebrew.
python=/usr/bin/python3

work=$(mktemp -d)
mount="$work/mnt"
brew_dir=""
hidden=""

cleanup() {
  if [ -n "$hidden" ]; then
    sudo mv "$hidden" "$brew_dir"
  fi
  hdiutil detach "$mount" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

mkdir "$mount"
hdiutil attach -nobrowse -readonly -mountpoint "$mount" "$dmg" >/dev/null
[ -d "$mount/konCePCja.app" ] || {
  echo "!! the image holds no konCePCja.app" >&2
  exit 1
}
cp -R "$mount/konCePCja.app" "$work/"
app="$work/konCePCja.app"

# The copy must carry a valid signature: an unsigned or broken one is killed
# at launch on Apple silicon.
codesign --verify --deep --strict "$app"
"$here/../../tools/macos_bundle_libs.sh" --check "$app" koncepcja

if [ "${KONCPC_SMOKE_HIDE_HOMEBREW:-0}" = 1 ]; then
  brew_dir=$(brew --prefix)
  [ -d "$brew_dir" ] || {
    echo "!! no Homebrew at $brew_dir to hide" >&2
    exit 1
  }
  sudo mv "$brew_dir" "$brew_dir.hidden-for-smoke"
  hidden="$brew_dir.hidden-for-smoke"
  echo "Homebrew at $brew_dir is out of reach for this test"
fi

"$python" "$here/package_smoke.py" "$app/Contents/MacOS/koncepcja" "$version"
