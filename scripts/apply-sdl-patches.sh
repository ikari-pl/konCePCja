#!/usr/bin/env bash
# Applies vendor/sdl-patches/*.patch to vendor/SDL (safe to run again).
set -euo pipefail
exec cmake -P "$(dirname "$0")/apply-sdl-patches.cmake"
