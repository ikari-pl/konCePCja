#!/bin/sh
# Tests of the scripts the release and pull request workflows run, without
# network or Apple tools: tools/macos_notarize.sh and
# .github/scripts/dco-check.js. They start no emulator; they sit here because
# run_tests.sh is what every CI build job already runs.
set -e

cd "$(dirname "$0")/../../.." || exit 1
"${PYTHON:-python3}" tools/test_macos_notarize.py

# Every GitHub runner has node, which also runs dco-check.js itself.
if command -v node >/dev/null 2>&1; then
  node .github/scripts/dco-check.test.js
elif [ -n "${CI:-}" ]; then
  echo "FAIL: no node on PATH -- the DCO check cannot be tested"
  exit 1
else
  echo "SKIP: no node on PATH, .github/scripts/dco-check.test.js not run"
fi
