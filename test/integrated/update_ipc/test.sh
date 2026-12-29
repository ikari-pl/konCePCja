#!/bin/sh
# Runs test_update_ipc.py (the `update` IPC command with the updater off) as
# part of `make e2e_test`. run_tests.sh globs */test.sh, so this directory is
# all the wiring it needs.
set -e

PYTHON=${PYTHON:-python3}
if ! command -v "$PYTHON" >/dev/null 2>&1; then
  # Fail closed, same reasoning as ../ipc/test.sh.
  if [ "${KONCPC_ALLOW_SKIP_IPC:-0}" = "1" ]; then
    echo "SKIP: no $PYTHON on PATH (KONCPC_ALLOW_SKIP_IPC=1)"
    exit 77
  fi
  echo "FAIL: no $PYTHON on PATH -- the update IPC test cannot run"
  exit 1
fi

cd "$(dirname "$0")/../../.." || exit 1
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy exec "$PYTHON" test/integrated/test_update_ipc.py
