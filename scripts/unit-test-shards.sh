#!/usr/bin/env bash
# Runs ./test_runner split over several processes, for the slow (coverage)
# build. Every test runs exactly once.
#   scripts/unit-test-shards.sh [shards]     (default: the number of cores)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

SHARDS=${1:-$(getconf _NPROCESSORS_ONLN)}
LOGS=$(mktemp -d)
trap 'rm -rf "$LOGS"' EXIT

names=()
pids=()
# start <name> <filter> [VAR=value ...]
start() {
  local name=$1 filter=$2
  shift 2
  # Tests write to the temporary directory under fixed names.
  mkdir "$LOGS/$name.tmp"
  env "$@" TMPDIR="$LOGS/$name.tmp" ./test_runner --gtest_shuffle \
    --gtest_filter="$filter" >"$LOGS/$name.log" 2>&1 &
  names+=("$name")
  pids+=("$!")
}

# These listen on fixed ports, so they share one process.
start m4http '*M4Http*'
for ((i = 0; i < SHARDS; i++)); do
  start "shard-$i" '-*M4Http*' "GTEST_TOTAL_SHARDS=$SHARDS" \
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
