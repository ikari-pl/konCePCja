#!/bin/bash
# Smoke test for the macOS disk image (beads-7f0u, GitHub #166) and for the
# zip with the bare binary.
#
#   macos_package_smoke.sh <konCePCja.dmg | koncepcja-macos.zip> [version]
#
# The version defaults to the one in .release-please-manifest.json, the single
# place it is written.
#
# Does what a user does: mounts the image, copies konCePCja.app out of it, and
# starts the copy; or unpacks the zip and starts what is in it. The checks are test/integrated/package_smoke.py's
# (--version, then boot and run BASIC, with a window on dummy drivers and in
# the -H loop).
#
# KONCPC_SMOKE_HIDE_HOMEBREW=1 (CI sets it) renames Homebrew's directory away
# for the duration and puts it back after, whatever happens. The machine that
# builds the image has the libraries the build linked against, so the app
# would start there even if it had not brought its own: v6.6.0 and v6.7.0
# shipped that way. With Homebrew gone, a library the bundle forgot is
# missing here as it is on a user's Mac. Needs sudo, so never set it on your
# own machine.
#
# The app's signature and its library references are checked here as well as
# in `make macos_bundle`: there it is the bundle the build left, here the copy
# that came out of the image, which on a release has been signed again.
set -euo pipefail

[ $# -eq 1 ] || [ $# -eq 2 ] || {
  echo "usage: $0 <konCePCja.dmg | koncepcja-macos.zip> [version]" >&2
  exit 2
}
package=$1
here=$(cd "$(dirname "$0")" && pwd)
version=${2:-$(sed -n 's/.*"\."[[:space:]]*:[[:space:]]*"\([0-9][^"]*\)".*/\1/p' "$here/../../.release-please-manifest.json")}
[ -n "$version" ] || {
  echo "!! no version given and none in .release-please-manifest.json" >&2
  exit 2
}
# macOS's own Python: Homebrew's goes away with Homebrew.
python=/usr/bin/python3

work=$(mktemp -d)
mount="$work/mnt"
brew_dir=""
hidden=""

# Putting Homebrew back comes first and nothing here may stop it: the rest of
# the job builds with it.
cleanup() {
  set +e
  if [ -n "$hidden" ] && [ -d "$hidden" ] && [ ! -e "$brew_dir" ]; then
    sudo mv "$hidden" "$brew_dir" ||
      echo "!! could not put Homebrew back: it is at $hidden" >&2
  fi
  hdiutil detach "$mount" >/dev/null 2>&1 ||
    { sleep 2 && hdiutil detach -force "$mount" >/dev/null 2>&1; }
  # Never delete through a volume that would not unmount.
  if mount | grep -q " on $mount "; then
    echo "!! $mount is still mounted; leaving $work in place" >&2
  else
    rm -rf "$work"
  fi
}
trap cleanup EXIT

case "$package" in
  *.zip)
    ditto -x -k "$package" "$work/zip"
    app="$work/zip/koncepcja-macos"
    exe="$app/koncepcja"
    contents=$app
    [ -f "$exe" ] || {
      echo "!! the zip holds no koncepcja-macos/koncepcja" >&2
      exit 1
    }
    ;;
  *)
    mkdir "$mount"
    # "Resource busy" right after the image was written is not rare.
    attached=0
    for _ in 1 2 3; do
      if hdiutil attach -nobrowse -readonly -mountpoint "$mount" "$package" >/dev/null; then
        attached=1
        break
      fi
      sleep 5
    done
    [ "$attached" = 1 ] || {
      echo "!! could not mount $package" >&2
      exit 1
    }
    [ -d "$mount/konCePCja.app" ] || {
      echo "!! the image holds no konCePCja.app" >&2
      exit 1
    }
    [ "$(readlink "$mount/Applications")" = /Applications ] || {
      echo "!! the image holds no link to /Applications" >&2
      exit 1
    }
    # The window's layout and its picture (tools/make_dmg.sh).
    if [ "${KONCPC_DMG_PLAIN:-0}" != 1 ]; then
      [ -s "$mount/.DS_Store" ] && [ -s "$mount/.background.tiff" ] || {
        echo "!! the image's window has no design" >&2
        exit 1
      }
    fi
    cp -R "$mount/konCePCja.app" "$work/"
    app="$work/konCePCja.app"
    exe="$app/Contents/MacOS/koncepcja"
    contents="$app/Contents/Resources"
    ;;
esac

# The copy must carry a valid signature: an unsigned or broken one is killed
# at launch on Apple silicon.
if [ -d "$app/Contents" ]; then
  codesign --verify --deep --strict "$app"
else
  codesign --verify --strict "$exe" "$app"/lib/*.dylib
fi
"$here/../../tools/macos_bundle_libs.sh" --check "$app" koncepcja

# The bundle's list of its own files must name them all: the program takes
# any other file for the user's and keeps updates off (config_location.h).
if [ -d "$app/Contents" ]; then
  seal='^((Frameworks/.*/)?_CodeSignature/)?CodeResources$'
  (cd "$app/Contents" && find . ! -type d | sed 's,^\./,,' |
    grep -Ev "$seal" | LC_ALL=C sort) >"$work/have"
  grep -Ev "$seal" "$app/Contents/Resources/shipped-files.txt" >"$work/listed" || true
  diff "$work/listed" "$work/have" || {
    echo "!! Resources/shipped-files.txt does not name the bundle's files" >&2
    exit 1
  }
fi

# The oldest macOS a Mach-O file runs on (LC_BUILD_VERSION, or
# LC_VERSION_MIN_MACOSX in an older file).
minos_of() {
  otool -l "$1" | awk '
    $1 == "cmd" { cmd = $2 }
    cmd == "LC_BUILD_VERSION" && $1 == "minos" { print $2 }
    cmd == "LC_VERSION_MIN_MACOSX" && $1 == "version" { print $2 }' |
    sort -t. -k1,1n -k2,2n -k3,3n | tail -1
}

if [ -d "$app/Contents" ]; then
  # Info.plist as Sparkle and Launch Services read it.
  plist="$app/Contents/Info.plist"
  plist_get() { /usr/libexec/PlistBuddy -c "Print :$1" "$plist" 2>/dev/null; }
  bundle_version=$(plist_get CFBundleVersion || true)
  [[ "$bundle_version" =~ ^[0-9]+(\.[0-9]+)*$ ]] || {
    echo "!! CFBundleVersion is '$bundle_version', not a number" >&2
    exit 1
  }
  [ -n "$(plist_get LSMinimumSystemVersion || true)" ] || {
    echo "!! Info.plist has no LSMinimumSystemVersion" >&2
    exit 1
  }
  # The name in the menu bar and in the system's lists. Without these it is
  # the executable's, "koncepcja" (beads-1w33).
  for key in CFBundleName CFBundleDisplayName; do
    [ "$(plist_get "$key" || true)" = konCePCja ] || {
      echo "!! $key is '$(plist_get "$key" || true)', not konCePCja" >&2
      exit 1
    }
  done
  # Nothing in the bundle may need a newer macOS than the bundle says: one
  # library built for a newer system stops the app loading there, whatever the
  # executable's own minimum. Each Mach-O's minos against LSMinimumSystemVersion.
  min_os=$(plist_get LSMinimumSystemVersion)
else
  # The zip has no Info.plist: the executable says what it runs on, and no
  # library may need more.
  min_os=$(minos_of "$exe")
fi
# 0 when version $1 <= $2, numerically, component by component.
version_le() {
  awk -v a="$1" -v b="$2" 'BEGIN {
    n = split(a, x, "."); m = split(b, y, ".");
    for (i = 1; i <= (n > m ? n : m); i++) {
      if (x[i] + 0 < y[i] + 0) exit 0;
      if (x[i] + 0 > y[i] + 0) exit 1;
    }
    exit 0 }'
}
too_new=0
while IFS= read -r -d '' f; do
  file -b "$f" | grep -q '^Mach-O' || continue
  minos=$(minos_of "$f")
  if [ -z "$minos" ]; then
    echo "!! ${f#"$app"/} has no minimum macOS version" >&2
    too_new=1
  elif ! version_le "$minos" "$min_os"; then
    echo "!! ${f#"$app"/} needs macOS $minos, the package says $min_os" >&2
    too_new=1
  fi
done < <(find "$app" -type f -print0)
[ "$too_new" = 0 ] || {
  echo "!! the package holds code for a newer macOS than $min_os" >&2
  exit 1
}
echo "every Mach-O in the package runs on macOS $min_os"
# A bundle with Sparkle (a release build) must be able to update itself:
# the framework signed as part of the app, and the feed and its key set.
if [ -d "$app/Contents/Frameworks/Sparkle.framework" ]; then
  if otool -l "$exe" | grep -F 'path @executable_path/vendor/Sparkle ' >/dev/null; then
    echo "!! the bundle still searches the checkout for Sparkle" >&2
    exit 1
  fi
  codesign --verify --strict "$app/Contents/Frameworks/Sparkle.framework"
  for key in SUFeedURL SUPublicEDKey; do
    [ -n "$(plist_get "$key" || true)" ] || {
      echo "!! the bundle has Sparkle but Info.plist has no $key" >&2
      exit 1
    }
  done
  echo "Sparkle: framework signed, feed $(plist_get SUFeedURL)"
fi

if [ "${KONCPC_SMOKE_HIDE_HOMEBREW:-0}" = 1 ]; then
  brew_dir=$(brew --prefix)
  # Only the Apple-silicon prefix holds nothing but Homebrew. /usr/local on
  # an Intel Mac holds other things too, and is not ours to move.
  [ "$brew_dir" = /opt/homebrew ] && [ -d "$brew_dir" ] || {
    echo "!! will not hide Homebrew at '$brew_dir' (only /opt/homebrew)" >&2
    exit 1
  }
  [ ! -e "$brew_dir.hidden-for-smoke" ] || {
    echo "!! $brew_dir.hidden-for-smoke is left from an earlier run" >&2
    exit 1
  }
  hidden="$brew_dir.hidden-for-smoke"
  sudo mv "$brew_dir" "$hidden"
  # Evidence that it worked: without this a failed rename would let the test
  # pass on the build's libraries, which is the fault it exists to catch.
  [ ! -e "$brew_dir" ] || {
    echo "!! Homebrew is still at $brew_dir" >&2
    exit 1
  }
  echo "Homebrew at $brew_dir is out of reach for this test"
fi

"$python" "$here/package_contents.py" "$contents" macos
[ ! -d "$app/Contents" ] || [ -f "$contents/koncepcja.icns" ] || {
  echo "!! the bundle has no Contents/Resources/koncepcja.icns (its icon)" >&2
  exit 1
}
"$python" "$here/package_smoke.py" "$exe" "$version" "$app"
