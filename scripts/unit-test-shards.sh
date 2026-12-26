#!/usr/bin/env bash
# Runs the unit suite split over several processes. Every test runs exactly
# once.
#   scripts/unit-test-shards.sh [shards]     (default: the number of cores)
# TEST_RUNNER names another binary than ./test_runner. On Windows it runs in
# Git Bash.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

TEST_RUNNER=${TEST_RUNNER:-./test_runner}
[ -x "$TEST_RUNNER" ] || {
  echo "no test runner at $TEST_RUNNER" >&2
  exit 2
}
SHARDS=${1:-${NUMBER_OF_PROCESSORS:-$(getconf _NPROCESSORS_ONLN)}}
[[ $SHARDS =~ ^[1-9][0-9]*$ ]] || {
  echo "bad number of shards: $SHARDS" >&2
  exit 2
}
# A part that hangs is stopped, so that its log names the test. macOS has no
# timeout(1); Homebrew's coreutils call it gtimeout.
# The same part takes 6 minutes on one hosted runner and 20 on another.
LIMIT=()
for t in timeout gtimeout; do
  if command -v "$t" >/dev/null; then
    LIMIT=("$t" -k 10 "${SHARD_TIMEOUT:-2100}")
    break
  fi
done
LOGS=$(mktemp -d)
trap 'rm -rf "$LOGS"' EXIT

names=()
pids=()
# start <name> <filter> [VAR=value ...]
start() {
  local name=$1 filter=$2
  shift 2
  # Tests write to the temporary directory under fixed names.
  local tmp=$LOGS/$name.tmp
  mkdir "$tmp"
  # Windows reads TMP and TEMP, and wants its own form of the path.
  if command -v cygpath >/dev/null; then tmp=$(cygpath -w "$tmp"); fi
  env "$@" TMPDIR="$tmp" TMP="$tmp" TEMP="$tmp" ${LIMIT[@]+"${LIMIT[@]}"} \
    "$TEST_RUNNER" --gtest_shuffle --gtest_filter="$filter" \
    >"$LOGS/$name.log" 2>&1 &
  names+=("$name")
  pids+=("$!")
}

# These need a port to themselves, so they share one process.
PORTS='*M4Http*:M4BoardNet*:RemoteSession*'
# These start the IPC server, which has only ten ports to choose from
# (6543-6552): one process, however many shards there are.
IPC='Ipc*:RomSlots*'
start ports "$PORTS"
start ipc "$IPC"
for ((i = 0; i < SHARDS; i++)); do
  start "shard-$i" "-$PORTS:$IPC" "GTEST_TOTAL_SHARDS=$SHARDS" \
    "GTEST_SHARD_INDEX=$i"
done

failed=0
for i in "${!pids[@]}"; do
  rc=0
  wait "${pids[$i]}" || rc=$?
  log=$LOGS/${names[$i]}.log
  # A shard that died or ran nothing has no "PASSED" line.
  if ((rc != 0)) || ! grep -Eq '^\[  PASSED  \] [1-9]' "$log"; then
    failed=1
    echo "=== ${names[$i]}: FAILED (exit $rc)"
    cat "$log"
  else
    echo "=== ${names[$i]}: $(grep -E '^\[  PASSED' "$log")"
  fi
done
exit "$failed"
