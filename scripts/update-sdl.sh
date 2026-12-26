#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SDL_DIR="$ROOT/vendor/SDL"

if [ ! -d "$SDL_DIR" ]; then
  echo "SDL submodule not found at $SDL_DIR" >&2
  exit 1
fi

cd "$SDL_DIR"

# fetch latest tags and update to latest release tag (override with SDL_REF if set)
git fetch --tags origin
REF=${SDL_REF:-$(git tag -l 'release-*' | sort -V | tail -n1)}

echo "Updating SDL to $REF"

# An SDL build leaves the patches applied, and git does not move over them.
# Newest first; one that is not in is skipped.
patches=("$ROOT"/vendor/sdl-patches/*.patch)
for ((i = ${#patches[@]} - 1; i >= 0; i--)); do
  if git apply --reverse --check "${patches[i]}" 2>/dev/null; then
    git apply --reverse "${patches[i]}"
  fi
done

git checkout "$REF"

git status --porcelain

cd "$ROOT"

scripts/apply-sdl-patches.sh
