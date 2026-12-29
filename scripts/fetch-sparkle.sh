#!/bin/bash
# Fetch Sparkle (the macOS updater framework) into vendor/Sparkle/.
#
#   scripts/fetch-sparkle.sh
#
# Downloads the pinned release, checks its SHA-256 and unpacks it in a fresh
# staging directory under vendor/ (the same volume, so the swap is a rename),
# then moves Sparkle.framework and the bin/ tools
# (sign_update, generate_keys, generate_appcast) into vendor/Sparkle/. The
# release build on macOS links the framework and embeds it in the bundle;
# CI signs the disk image with bin/sign_update. vendor/Sparkle/ is
# git-ignored. Rerun to replace it; a mismatched checksum stops the script
# before anything is unpacked.
set -euo pipefail

SPARKLE_VERSION=2.11.1
SPARKLE_SHA256=d1ab0b72bb04127d1bc3c530a65521a69399149c772d18937e4b5a18a73ade98
SPARKLE_URL="https://github.com/sparkle-project/Sparkle/releases/download/${SPARKLE_VERSION}/Sparkle-${SPARKLE_VERSION}.tar.xz"

ROOT=$(cd "$(dirname "$0")/.." && pwd)
dest="$ROOT/vendor/Sparkle"

mkdir -p "$ROOT/vendor"
work=$(mktemp -d "$ROOT/vendor/.sparkle-stage.XXXXXX")
trap 'rm -rf "$work"' EXIT

echo "Fetching Sparkle $SPARKLE_VERSION"
curl -fsSL --retry 3 -o "$work/sparkle.tar.xz" "$SPARKLE_URL"
actual=$(shasum -a 256 "$work/sparkle.tar.xz" | awk '{ print $1 }')
if [ "$actual" != "$SPARKLE_SHA256" ]; then
  echo "!! Sparkle-$SPARKLE_VERSION.tar.xz: sha256 $actual, expected $SPARKLE_SHA256" >&2
  exit 1
fi

mkdir "$work/unpacked"
tar -xJf "$work/sparkle.tar.xz" -C "$work/unpacked"
[ -d "$work/unpacked/Sparkle.framework" ] || {
  echo "!! the archive holds no Sparkle.framework" >&2
  exit 1
}

# Put the whole result together beside the download, then swap it in: a copy
# that fails half way must not leave a vendor/Sparkle the makefile accepts.
# ditto keeps the framework's symlinks and its signature intact.
staged="$work/Sparkle"
mkdir "$staged"
ditto "$work/unpacked/Sparkle.framework" "$staged/Sparkle.framework"
ditto "$work/unpacked/bin" "$staged/bin"
printf '%s\n' "$SPARKLE_VERSION" >"$staged/VERSION"
mkdir -p "$(dirname "$dest")"
rm -rf "$dest" && mv "$staged" "$dest"
echo "Sparkle $SPARKLE_VERSION is in $dest"
