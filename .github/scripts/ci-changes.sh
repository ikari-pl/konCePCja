#!/usr/bin/env bash
# Decide whether a change needs the build-and-test jobs, or touches only
# documentation. Reads changed paths on stdin (one per line) and prints
# "code=true" or "code=false". Anything it is unsure about counts as code.
#
# Docs-only means every path is one of:
#   *.md anywhere, docs/**, doc/**, manual/**, resources/screenshots/**,
#   .github/ISSUE_TEMPLATE/**
# except these, which tests or the build read, so they always need a build:
#   AGENTS.md, CLAUDE.md  - AgentsDocDrift (test/argparse.cpp) checks them
#                           against the config loader
#   debian/**, .github/workflows/** - packaging and CI definitions
# README.md, LICENSE.md and NOTICE.md are docs, but test/licence_files_test.cpp
# depends on them; ci-changes.yml re-runs those file checks without a build.
set -u
n=0
while IFS= read -r p; do
  [ -z "$p" ] && continue
  n=$((n + 1))
  case "$p" in
    AGENTS.md|CLAUDE.md|debian/*|.github/workflows/*) echo "code=true"; exit 0 ;;
    *.md|docs/*|doc/*|manual/*|resources/screenshots/*|.github/ISSUE_TEMPLATE/*) ;;
    *) echo "code=true"; exit 0 ;;
  esac
done
# No paths at all means we could not tell: build.
if [ "$n" -gt 0 ]; then echo "code=false"; else echo "code=true"; fi
