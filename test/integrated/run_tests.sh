#!/bin/bash

OK=0
SKIPPED=0
TOTAL=0

echo "Starting integrated tests"

DIFF=diff
if [ -f "/c/cygwin/bin/diff.exe" ]
then
	DIFF=/c/cygwin/bin/diff.exe
fi
export DIFF=$DIFF
echo "Using diff: $DIFF"

SED=sed
if ! sed --version | grep GNU
then
  SED=gsed
fi
export SED=$SED
echo "Using sed: $SED"

# The GUI-mode suites (scr_style, dsk) open real windows and type into the CPC
# with autotype. KONCPC_TEST_WINDOW keeps those windows from taking focus,
# clicks or keystrokes, so someone using the machine can't corrupt a run.
export KONCPC_TEST_WINDOW=1

# Hard per-test cap: a hung emulator must FAIL its test, not stall the whole
# job until the CI timeout kills it. GNU `timeout` on Linux; `gtimeout`
# (coreutils) on macOS; unbounded only if neither exists.
TIMEOUT=""
for t in timeout gtimeout
do
  if command -v "$t" >/dev/null 2>&1
  then
    TIMEOUT="$t ${E2E_TEST_TIMEOUT:-300}"
    break
  fi
done
echo "Using per-test timeout: ${TIMEOUT:-none}"

for tst in */test.sh
do
  TSTDIR=`dirname "${tst}"`
  TSTNAME=`basename "$TSTDIR"`
  pushd "${TSTDIR}" >/dev/null

  echo ""
  echo " ** Running ${TSTNAME}: "
  BEGIN=`date +%s`
  result="FAIL"
  # $TIMEOUT is intentionally unquoted: empty -> no wrapper, else "timeout N".
  $TIMEOUT sh test.sh
  rc=$?
  # 77: the suite could not run here, which is neither a pass nor a failure.
  if [ $rc -eq 0 ]
  then
    let OK=$OK+1
    result="PASS"
  elif [ $rc -eq 77 ]
  then
    let SKIPPED=$SKIPPED+1
    result="SKIPPED"
  fi
  END=`date +%s`
  let TIMING=$END-$BEGIN
  echo " => ${TSTNAME}: ${result} (${TIMING}s)"

  [ $rc -eq 77 ] || let TOTAL=$TOTAL+1
  popd >/dev/null
done

echo ""
[ $SKIPPED -eq 0 ] || echo "Suites skipped: $SKIPPED"
echo -n "Integrated tests result: "
if [ $TOTAL -eq $OK ]
then
  echo "PASSED"
  exit 0
else
  echo "FAILED ($((100*$OK/$TOTAL))%)"
  exit 1
fi
