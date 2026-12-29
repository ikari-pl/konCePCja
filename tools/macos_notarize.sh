#!/bin/bash
# Notarize release files and staple the disk images.
#
#   APPLE_ID=... APPLE_TEAM_ID=... APPLE_APP_PASSWORD=... \
#     tools/macos_notarize.sh <file.dmg | file.zip> ...
#
# Exits 0 only when Apple accepted every file and every .dmg is stapled (a
# .zip cannot be: macOS asks Apple about its contents when they first run).
# The release workflow publishes nothing unless this succeeds, so one failed
# request, or an answer that is not JSON, is tried again instead of deciding
# the result.
#
# KONCPC_NOTARY_WAIT_S replaces the 30 s between polls (the test uses 0).
set -euo pipefail

die() {
  echo "macos_notarize: $*" >&2
  exit 1
}

[ $# -ge 1 ] || die "usage: $0 <file.dmg | file.zip> ..."
wait_s=${KONCPC_NOTARY_WAIT_S:-30}
max_polls=120

# Run notarytool with the account. Its warnings go to the log through stderr
# and never into the JSON on stdout.
notary() {
  xcrun notarytool "$@" --apple-id "$APPLE_ID" --team-id "$APPLE_TEAM_ID" \
    --password "$APPLE_APP_PASSWORD" --output-format json
}

# One field of the JSON on stdin, or nothing when it is missing or stdin is
# not JSON.
field() {
  python3 -c '
import json, sys
try:
    print(json.load(sys.stdin).get(sys.argv[1], ""))
except (ValueError, AttributeError):
    pass' "$1"
}

ids=()
for file in "$@"; do
  id=""
  for attempt in 1 2 3; do
    out=$(notary submit "$file") || true
    id=$(printf '%s' "$out" | field id)
    [ -z "$id" ] || break
    echo "Submitting $file failed (attempt $attempt): $out"
    sleep "$wait_s"
  done
  [ -n "$id" ] || die "could not submit $file"
  echo "Submitted $file: $id"
  ids+=("$id")
done

polls=0
for id in "${ids[@]}"; do
  while :; do
    polls=$((polls + 1))
    [ "$polls" -le "$max_polls" ] || die "timed out waiting for $id"
    sleep "$wait_s"
    out=$(notary info "$id") || true
    status=$(printf '%s' "$out" | field status)
    echo "Poll $polls: $id: ${status:-no answer}"
    case "$status" in
      Accepted) break ;;
      Invalid | Rejected) die "Apple refused $id: $out" ;;
    esac
  done
done

for file in "$@"; do
  case "$file" in *.dmg) ;; *) continue ;; esac
  stapled=0
  # The ticket can take a moment to reach the server stapler asks.
  for _ in 1 2 3 4 5; do
    if xcrun stapler staple "$file"; then
      stapled=1
      break
    fi
    sleep "$wait_s"
  done
  [ "$stapled" = 1 ] || die "could not staple $file"
done
echo "Notarized: $*"
