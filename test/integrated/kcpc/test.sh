#!/bin/sh
# Runs the KCPC binary-protocol suite (test_exit_criterion.py, test_kcpc.py,
# test_fb_ring.py, test_connect_video.py, test_connect_input.py,
# test_connect_devtools.py) as part of `make e2e_test`. run_tests.sh globs
# */test.sh,
# so this directory is all the wiring it needs.
#
# test_kcpc.py twice, because the server sits beside two different emulation loops: under
# -H the main thread runs the frames, in the GUI build a Z80 thread does while
# a render thread draws. Under SDL's dummy drivers the GUI build still runs
# both threads, so --gui exercises the pause lease against the threaded loop.
set -e

PYTHON=${PYTHON:-python3}
if ! command -v "$PYTHON" >/dev/null 2>&1; then
  # Fail closed, same reasoning as ../ipc/test.sh.
  if [ "${KONCPC_ALLOW_SKIP_IPC:-0}" = "1" ]; then
    echo "SKIP: no $PYTHON on PATH (KONCPC_ALLOW_SKIP_IPC=1)"
    exit 77
  fi
  echo "FAIL: no $PYTHON on PATH -- the KCPC suite cannot run"
  exit 1
fi

cd "$(dirname "$0")/../../.." || exit 1
# The exit criterion of phase 3 first: one test that says the port does what
# it is for (docs/protocol/kcpc-binary-v1.md, section 16).
"$PYTHON" test/integrated/kcpc/test_exit_criterion.py
"$PYTHON" test/integrated/kcpc/test_kcpc.py
"$PYTHON" test/integrated/kcpc/test_kcpc.py --gui
# The exit criterion of phase 4: the frame ring, read by another process
# (the reference client and tools/fb_dump), is the frame the core hashes.
"$PYTHON" test/integrated/kcpc/test_fb_ring.py
"$PYTHON" test/integrated/kcpc/test_fb_ring.py --gui
# Phase 5's first slice: the GUI started with --connect shows a -H core's
# frames, mirrors its run state and pauses/runs it (beads-3sp.3).
"$PYTHON" test/integrated/kcpc/test_connect_video.py
# DevTools over the wire: the frontend's registers, memory and disassembly
# are the core's, and its steps and edits land on the core (beads-3sp.6).
"$PYTHON" test/integrated/kcpc/test_connect_devtools.py
# Typing into the remote core: keys, text and joysticks from the frontend
# reach the core's matrix and BASIC (beads-3sp.4).
"$PYTHON" test/integrated/kcpc/test_connect_input.py
