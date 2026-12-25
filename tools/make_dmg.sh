#!/bin/bash
# Builds the macOS disk image: the app, a link to Applications and the window
# that shows to drag one onto the other.
#
#   make_dmg.sh <konCePCja.app> <out.dmg> [volume name]
#
# The layout is tools/dmg/settings.py. dmgbuild writes it without the Finder,
# so this also runs where nobody is logged in. It comes from PyPI into
# $KONCPC_DMG_VENV (default obj/dmg-venv), pinned by hash; only the first run
# needs the network. KONCPC_DMG_PLAIN=1 leaves the design out and needs none.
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

build() {
  if [ "${KONCPC_DMG_PLAIN:-0}" = 1 ]; then
    hdiutil create -volname "$volume" -srcfolder "$stage" -ov -format UDZO "$dmg"
  else
    "$venv/bin/python" -m dmgbuild -s "$here/dmg/settings.py" \
      -D app="$app" -D background="$here/dmg/background.png" "$volume" "$dmg"
  fi
}

if [ "${KONCPC_DMG_PLAIN:-0}" = 1 ]; then
  stage=$(mktemp -d)
  trap 'rm -rf "$stage"' EXIT
  ditto "$app" "$stage/$(basename "$app")"
  ln -s /Applications "$stage/Applications"
else
  venv=${KONCPC_DMG_VENV:-$here/../obj/dmg-venv}
  want=$(cat "$here/dmg/requirements.txt")
  if [ "$(cat "$venv/installed.txt" 2>/dev/null)" != "$want" ]; then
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
  if build; then
    echo "$dmg"
    exit 0
  fi
  rm -f "$dmg"
  [ "$try" = 3 ] || sleep 5
done
echo "!! could not build $dmg" >&2
exit 1
