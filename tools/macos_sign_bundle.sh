#!/bin/bash
# Sign a macOS .app bundle inside out, without --deep.
#
#   tools/macos_sign_bundle.sh <App.app> [identity]
#
# A directory without Contents/ is the unpacked macOS zip: its lib/*.dylib and
# its koncepcja are signed instead.
#
# The identity defaults to "Developer ID Application" when the keychain has
# one, and to ad-hoc ("-") otherwise, as the makefile's SIGN_MACOS does. A
# Developer ID signature gets the hardened runtime (--options runtime); an
# ad-hoc one does not (library validation would then refuse the bundle's
# own libraries).
#
# Order, innermost first, as Sparkle's documentation gives it for signing
# outside Xcode (sparkle-project.org/documentation/sandboxing, "Code
# signing"): the bundled libraries, then Sparkle's Installer.xpc,
# Downloader.xpc (keeping its entitlements), Autoupdate, Updater.app and
# Sparkle.framework itself, and the app last. --deep is not used: it would
# re-sign Downloader.xpc without its entitlements.
set -euo pipefail

die() {
  echo "macos_sign_bundle: $*" >&2
  exit 1
}

[ $# -ge 1 ] && [ $# -le 2 ] || die "usage: $0 <App.app> [identity]"
app=$1
if [ -d "$app/Contents" ]; then
  fw="$app/Contents/Frameworks"
  main=$app
else
  fw="$app/lib"
  main="$app/koncepcja"
  [ -f "$main" ] || die "$app is neither an app bundle nor an unpacked zip"
fi
if [ $# -eq 2 ]; then
  identity=$2
elif security find-identity -v -p codesigning 2>/dev/null |
  grep -q "Developer ID Application"; then
  identity="Developer ID Application"
else
  identity=-
fi

flags=(--force -s "$identity")
[ "$identity" = - ] || flags+=(--options runtime)

sign() {
  codesign "${flags[@]}" "$@"
}

xattr -cr "$app" 2>/dev/null || true

for lib in "$fw"/*.dylib; do
  [ -f "$lib" ] || continue
  sign "$lib"
done

sparkle="$fw/Sparkle.framework"
if [ -d "$sparkle" ]; then
  b="$sparkle/Versions/B"
  [ -d "$b/XPCServices/Installer.xpc" ] && sign "$b/XPCServices/Installer.xpc"
  [ -d "$b/XPCServices/Downloader.xpc" ] &&
    sign --preserve-metadata=entitlements "$b/XPCServices/Downloader.xpc"
  sign "$b/Autoupdate"
  sign "$b/Updater.app"
  sign "$sparkle"
fi

sign "$main"
if [ "$identity" = - ]; then
  echo "Ad-hoc signed $app"
else
  echo "Signed $app with $identity"
fi
