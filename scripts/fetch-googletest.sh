#!/usr/bin/env bash
# Fetches the GoogleTest commit the tests are built with into googletest/. The
# makefile and msvc.yml run this; CMakeLists.txt reads the commit from here.
set -euo pipefail
COMMIT=b514bdc898e2951020cbdca1304b75f5950d1f59  # v1.15.2
cd "$(dirname "$0")/.."
if [ -e googletest ]; then
  echo "googletest/ is there already" >&2
  exit 0
fi
# Moved into place when complete: the makefile takes any googletest/ as done.
rm -rf googletest.part
git init -q googletest.part
git -C googletest.part fetch -q --depth 1 https://github.com/google/googletest.git "$COMMIT"
git -C googletest.part checkout -q FETCH_HEAD
mv googletest.part googletest
