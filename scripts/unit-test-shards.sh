#!/usr/bin/env bash
# Runs ./test_runner split over several processes, for the slow (coverage)
# build. Every test runs exactly once.
#   scripts/unit-test-shards.sh [shards]     (default: the number of cores)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

SHARDS=${1:-$(getconf _NPROCESSORS_ONLN)}
[[ $SHARDS =~ ^[1-9][0-9]*$ ]] || {
  echo "bad number of shards: $SHARDS" >&2
  exit 2
}
# A part that hangs is stopped, so that its log names the test. Stock macOS has
# no timeout(1).
LIMIT=()
if command -v timeout >/dev/null; then
  LIMIT=(timeout -k 10 "${SHARD_TIMEOUT:-1200}")
fi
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
  env "$@" TMPDIR="$LOGS/$name.tmp" ${LIMIT[@]+"${LIMIT[@]}"} \
    ./test_runner --gtest_shuffle --gtest_filter="$filter" \
    >"$LOGS/$name.log" 2>&1 &
  names+=("$name")
  pids+=("$!")
}

# These need a port to themselves, so they share one process.
PORTS='*M4Http*:KcpcServer*:RemoteSession*'
start ports "$PORTS"
for ((i = 0; i < SHARDS; i++)); do
  start "shard-$i" "-$PORTS" "GTEST_TOTAL_SHARDS=$SHARDS" \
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
