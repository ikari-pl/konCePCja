#!/bin/bash
# Make a macOS .app bundle carry every library it loads (beads-9ejk, GitHub
# issue #166).
#
#   tools/macos_bundle_libs.sh <App.app> <executable name> [search dir ...]
#   tools/macos_bundle_libs.sh --check <App.app> <executable name>
#
# A directory without Contents/ is the unpacked macOS zip: the executable sits
# at its top and the libraries go to lib/ instead of Contents/Frameworks.
#
# Without --check: walks what the executable loads, then what those libraries
# load, and so on, until nothing new turns up (FreeType loads libpng and
# Brotli's decoder, which loads Brotli's common library: the executable names
# none of the Brotli ones). Every library that is not part of macOS is copied
# into Contents/Frameworks and every reference to it, in the executable and in
# the copies, is rewritten to point inside the bundle. A search dir is where an
# "@rpath/..." name is looked up when the library that names it does not sit
# beside it (the vendored SDL3).
#
# With --check: changes nothing, and fails if the executable or any bundled
# library still names a file outside the bundle and outside macOS, or names a
# bundled file that is not there. This is the test that would have caught the
# v6.6.0 and v6.7.0 disk images: they started on the machine that built them,
# because Homebrew's copies were there, and nowhere else.
#
# Signing comes after this script: install_name_tool invalidates a signature.
#
# Sparkle.framework is skipped: the makefile embeds it whole (see is_sparkle).
#
# Written for the bash 3.2 that ships with macOS (no associative arrays).
set -euo pipefail

die() {
  echo "macos_bundle_libs: $*" >&2
  exit 1
}

# The names a Mach-O file loads, one per line, without its own id. A file
# with several architectures prints a "<path> (architecture X):" header per
# slice: those lines end in a colon and are not names.
deps_of() {
  local file=$1 own
  # An executable has no id: grep then finds nothing, which is not an error.
  own=$(otool -D "$file" | grep -v ':$' | head -1 || true)
  otool -L "$file" | grep -v ':$' | awk '{ print $1 }' | sort -u |
    while read -r dep; do
      [ "$dep" = "$own" ] || echo "$dep"
    done
}

# deps_of into the variable `deps`, or stop. Everything loads libSystem, so a
# file that seems to load nothing means otool failed or is missing, and both
# modes would then report success over a bundle they never looked at.
read_deps() {
  deps=$(deps_of "$1") || die "could not list what $1 loads"
  [ -n "$deps" ] || die "otool lists nothing for $1"
}

# install_name_tool, with its "will invalidate the code signature" warning
# kept quiet (signing comes after) and a real failure reported.
rewrite() {
  local out
  out=$(install_name_tool "$@" 2>&1) || die "install_name_tool $* failed: $out"
}

# Is library $1 already in the list of bundled ones? An exact match on the
# name: a dot in it is not a wildcard.
bundled() {
  awk -F '\t' -v n="$1" '$1 == n { found = 1 } END { exit !found }' "$sources"
}

is_system() {
  case "$1" in
    /usr/lib/* | /System/*) return 0 ;;
    *) return 1 ;;
  esac
}

# Sparkle.framework is not a loose library: the makefile copies it whole into
# Contents/Frameworks, where "@rpath/Sparkle.framework/..." finds it (the
# executable's rpath includes @executable_path/../Frameworks). Left alone
# here; --check only makes sure it is there.
is_sparkle() {
  case "$1" in
    @rpath/Sparkle.framework/*) return 0 ;;
    *) return 1 ;;
  esac
}

mode=bundle
if [ "${1:-}" = "--check" ]; then
  mode=check
  shift
fi
[ $# -ge 2 ] || die "usage: $0 [--check] <App.app> <executable name> [search dir ...]"
app=$1
if [ -d "$app/Contents" ]; then
  exe="$app/Contents/MacOS/$2"
  fw="$app/Contents/Frameworks"
  fw_ref="@executable_path/../Frameworks"
else
  exe="$app/$2"
  fw="$app/lib"
  fw_ref="@executable_path/lib"
fi
shift 2
[ -f "$exe" ] || die "no executable at $exe"

if [ "$mode" = check ]; then
  bad=0
  for file in "$exe" "$fw"/*.dylib; do
    [ -f "$file" ] || continue
    read_deps "$file"
    if [ "$file" = "$exe" ]; then
      here=$(dirname "$exe")
    else
      here=$fw
    fi
    while read -r dep; do
      is_system "$dep" && continue
      if is_sparkle "$dep"; then
        if [ ! -f "$fw/${dep#@rpath/}" ]; then
          echo "macos_bundle_libs: $(basename "$file") loads $dep, which is not in the bundle" >&2
          bad=1
        fi
        continue
      fi
      case "$dep" in
        @executable_path/*) target="$(dirname "$exe")/${dep#@executable_path/}" ;;
        @loader_path/*) target="$here/${dep#@loader_path/}" ;;
        *)
          echo "macos_bundle_libs: $(basename "$file") loads $dep, which is outside the bundle" >&2
          bad=1
          continue
          ;;
      esac
      if [ ! -f "$target" ]; then
        echo "macos_bundle_libs: $(basename "$file") loads $dep, which is not in the bundle" >&2
        bad=1
      fi
    done <<<"$deps"
  done
  [ "$bad" = 0 ] || die "the bundle is not self-contained"
  echo "macos_bundle_libs: the bundle loads only its own libraries and macOS's"
  exit 0
fi

mkdir -p "$fw"
workdir=$(mktemp -d)
trap 'rm -rf "$workdir"' EXIT
# One line per bundled library: "<name>\t<where it was copied from>". The
# source directory is where a library's own "@rpath/" and "@loader_path/"
# names are looked up.
sources="$workdir/sources"
: >"$sources"

# Where the file a load command names really is: prints the path, or nothing.
# $1 = the name, $2 = the directory the file that names it came from.
resolve() {
  local dep=$1 from=$2 leaf dir
  case "$dep" in
    @rpath/* | @loader_path/* | @executable_path/*)
      leaf=${dep#@*/}
      for dir in "$from" "${search_dirs[@]}"; do
        if [ -f "$dir/$leaf" ]; then
          echo "$dir/$leaf"
          return
        fi
      done
      ;;
    /*)
      [ -f "$dep" ] && echo "$dep"
      ;;
  esac
  return 0
}

search_dirs=("$@" "$fw")

# Copy what $1 (which came from directory $2) loads, and rewrite $1's
# references to the copies. $3 is how $1 refers to the Frameworks directory.
bundle_deps() {
  local file=$1 from=$2 prefix=$3 dep src name deps
  read_deps "$file"
  while read -r dep; do
    is_system "$dep" && continue
    is_sparkle "$dep" && continue
    name=$(basename "$dep")
    if ! bundled "$name"; then
      src=$(resolve "$dep" "$from")
      [ -n "$src" ] || die "$(basename "$file") loads $dep and it cannot be found"
      if ! [ "$src" -ef "$fw/$name" ]; then
        echo "Bundling '$src'"
        cp -f "$src" "$fw/$name"
      fi
      # Homebrew installs its libraries read-only.
      chmod u+w "$fw/$name"
      printf '%s\t%s\n' "$name" "$(dirname "$src")" >>"$sources"
      echo "$name" >>"$workdir/todo"
    fi
    if [ "$dep" != "$prefix/$name" ]; then
      rewrite -change "$dep" "$prefix/$name" "$file"
    fi
  done <<<"$deps"
}

: >"$workdir/todo"
bundle_deps "$exe" "$(dirname "$exe")" "$fw_ref"
# The list grows while it is read: a library's own libraries join the end.
done_count=0
while :; do
  total=$(wc -l <"$workdir/todo" | tr -d ' ')
  [ "$done_count" -lt "$total" ] || break
  done_count=$((done_count + 1))
  name=$(sed -n "${done_count}p" "$workdir/todo")
  from=$(awk -F '\t' -v n="$name" '$1 == n { print $2; exit }' "$sources")
  rewrite -id "$fw_ref/$name" "$fw/$name"
  bundle_deps "$fw/$name" "$from" "@loader_path"
done

echo "macos_bundle_libs: bundled $done_count libraries"
