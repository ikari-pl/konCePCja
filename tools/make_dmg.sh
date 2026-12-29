#!/bin/bash
# Builds the macOS disk image: the app, a link to Applications and the window
# that shows to drag one onto the other.
#
#   make_dmg.sh <konCePCja.app> <out.dmg> [volume name]
#
# The layout is tools/dmg/settings.py. dmgbuild writes it without the Finder,
# so this also runs where nobody is logged in. It needs Python 3.11 or later
# and comes from PyPI into obj/dmg-venv, pinned by hash; only the first run
# needs the network. KONCPC_DMG_PLAIN=1 leaves the design out and needs neither.
set -euo pipefail

if [ $# -lt 2 ] || [ ! -d "$1/Contents" ]; then
  echo "usage: $0 <konCePCja.app> <out.dmg> [volume name]" >&2
  exit 2
fi
app=${1%/}
dmg=$2
volume=${3:-konCePCja}
here=$(cd "$(dirname "$0")" && pwd)
rm -f "$dmg"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# ditto (dmgbuild's too) reports success when it could not read a file, so
# look at the app inside the image: its signature covers every file.
intact() {
  mkdir -p "$work/mount"
  hdiutil attach -nobrowse -readonly -mountpoint "$work/mount" "$dmg" >/dev/null || return 1
  local rc=0
  codesign --verify --deep --strict "$work/mount/$(basename "$app")" || rc=1
  hdiutil detach "$work/mount" >/dev/null ||
    { sleep 2; hdiutil detach -force "$work/mount" >/dev/null; } || rc=1
  return $rc
}

build() {
  if [ "${KONCPC_DMG_PLAIN:-0}" = 1 ]; then
    hdiutil create -volname "$volume" -srcfolder "$work/stage" -ov -format UDZO "$dmg"
  else
    "$venv/bin/python" -m dmgbuild -s "$here/dmg/settings.py" \
      -D app="$app" -D background="$here/dmg/background.png" "$volume" "$dmg"
  fi
}

if [ "${KONCPC_DMG_PLAIN:-0}" = 1 ]; then
  mkdir "$work/stage"
  ditto "$app" "$work/stage/$(basename "$app")"
  ln -s /Applications "$work/stage/Applications"
else
  venv=$here/../obj/dmg-venv
  want=$(cat "$here/dmg/requirements.txt")
  # The import fails when the Python the environment was made with is gone.
  if [ "$(cat "$venv/installed.txt" 2>/dev/null)" != "$want" ] ||
    ! "$venv/bin/python" -c 'import dmgbuild' 2>/dev/null; then
    python3 -c 'import sys; sys.exit(sys.version_info < (3, 11))' || {
      echo "!! the disk image's design needs Python 3.11 or later as python3; KONCPC_DMG_PLAIN=1 builds an image without it" >&2
      exit 1
    }
    rm -rf "$venv"
    python3 -m venv "$venv"
    "$venv/bin/python" -m pip install --quiet --disable-pip-version-check \
      --require-hashes --only-binary :all: -r "$here/dmg/requirements.txt" || {
      echo "!! could not install dmgbuild; KONCPC_DMG_PLAIN=1 builds an image without the design" >&2
      exit 1
    }
    printf '%s\n' "$want" > "$venv/installed.txt"
  fi
fi

# hdiutil now and then fails with "Resource busy".
for try in 1 2 3; do
  if build && intact; then
    echo "$dmg"
    exit 0
  fi
  rm -f "$dmg"
  [ "$try" = 3 ] || sleep 5
done
echo "!! could not build $dmg" >&2
exit 1
