#!/bin/sh
# Runs tools/test_make_appcast.py (the update feed generator, no network) as
# part of `make e2e_test`. It starts no emulator; it sits here because
# run_tests.sh is what every CI build job already runs. run_tests.sh globs
# */test.sh, so this directory is all the wiring it needs.
set -e

PYTHON=${PYTHON:-python3}
if ! command -v "$PYTHON" >/dev/null 2>&1; then
  # Fail closed, same reasoning as ../ipc/test.sh.
  if [ "${KONCPC_ALLOW_SKIP_IPC:-0}" = "1" ]; then
    echo "SKIP: no $PYTHON on PATH (KONCPC_ALLOW_SKIP_IPC=1)"
    exit 77
  fi
  echo "FAIL: no $PYTHON on PATH -- the appcast generator test cannot run"
  exit 1
fi

cd "$(dirname "$0")/../../.." || exit 1
exec "$PYTHON" tools/test_make_appcast.py
