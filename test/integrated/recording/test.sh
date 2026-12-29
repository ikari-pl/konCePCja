#!/bin/sh
# Runs the WAV/AVI/YM recording test (test_recording.py) as part of
# `make e2e_test`. run_tests.sh globs */test.sh, so this directory is all the
# wiring it needs.
#
# Twice, because a recording must not depend on the host: under -H no audio
# device is open and nothing is drawn, while the GUI build under SDL's dummy
# drivers opens one and runs the render thread (beads-vtww). The UI-free
# build runs it in its own CI step (test_recording.py --ui-free).
set -e

PYTHON=${PYTHON:-python3}
if ! command -v "$PYTHON" >/dev/null 2>&1; then
  # Fail closed, same reasoning as ../ipc/test.sh.
  if [ "${KONCPC_ALLOW_SKIP_IPC:-0}" = "1" ]; then
    echo "SKIP: no $PYTHON on PATH (KONCPC_ALLOW_SKIP_IPC=1)"
    exit 77
  fi
  echo "FAIL: no $PYTHON on PATH -- the recording test cannot run"
  exit 1
fi

cd "$(dirname "$0")/../../.." || exit 1
"$PYTHON" test/integrated/recording/test_recording.py
"$PYTHON" test/integrated/recording/test_recording.py --gui
