#!/bin/sh
# Copies into <dest> the files tools/runtime_files.txt lists, the ones a
# packaged konCePCja reads at run time, and nothing else:
#
#   stage_runtime_files.sh <dest> [macos]
#
# Every package (the .deb and AppImage through `make install`, the macOS
# bundle and zip, the MinGW zip) stages through this script. resources/ and
# rom/ also hold files for other platforms, files built into the executable
# and notes for people working on the tree, which used to ship (beads-pfwk).
set -eu

dest=${1:?usage: stage_runtime_files.sh <dest> [macos]}
platform=${2:-}
src=$(cd "$(dirname "$0")/.." && pwd)

while IFS= read -r line; do
  # A checkout with CRLF line endings (MSYS2) leaves a carriage return here.
  line=$(printf '%s' "$line" | tr -d '\r')
  case "$line" in
    ''|'#'*) continue ;;
    'macos: '*) [ "$platform" = macos ] || continue; line=${line#macos: } ;;
  esac
  mkdir -p "$dest/$(dirname "$line")"
  cp "$src/$line" "$dest/$line"
done < "$src/tools/runtime_files.txt"
