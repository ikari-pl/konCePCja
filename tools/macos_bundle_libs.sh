#!/bin/bash
# Make a macOS .app bundle carry every library it loads (beads-9ejk, GitHub
# issue #166).
#
#   tools/macos_bundle_libs.sh <App.app> <executable name> [search dir ...]
#   tools/macos_bundle_libs.sh --check <App.app> <executable name>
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
# Written for the bash 3.2 that ships with macOS (no associative arrays).
set -euo pipefail

die() {
  echo "macos_bundle_libs: $*" >&2
  exit 1
}

# The names a Mach-O file loads, one per line, without its own id.
deps_of() {
  local file=$1 own
  own=$(otool -D "$file" | tail -n +2 | head -1)
  otool -L "$file" | tail -n +2 | awk '{ print $1 }' |
    while read -r dep; do
      [ "$dep" = "$own" ] || echo "$dep"
    done
}

is_system() {
  case "$1" in
    /usr/lib/* | /System/*) return 0 ;;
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
exe="$app/Contents/MacOS/$2"
fw="$app/Contents/Frameworks"
shift 2
[ -f "$exe" ] || die "no executable at $exe"

if [ "$mode" = check ]; then
  bad=0
  for file in "$exe" "$fw"/*.dylib; do
    [ -f "$file" ] || continue
    if [ "$file" = "$exe" ]; then
      here=$(dirname "$exe")
    else
      here=$fw
    fi
    while read -r dep; do
      is_system "$dep" && continue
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
    done < <(deps_of "$file")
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
  local file=$1 from=$2 prefix=$3 dep src name
  while read -r dep; do
    is_system "$dep" && continue
    name=$(basename "$dep")
    if ! grep -q "^$name	" "$sources"; then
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
      install_name_tool -change "$dep" "$prefix/$name" "$file" 2>/dev/null
    fi
  done < <(deps_of "$file")
}

: >"$workdir/todo"
bundle_deps "$exe" "$(dirname "$exe")" "@executable_path/../Frameworks"
# The list grows while it is read: a library's own libraries join the end.
done_count=0
while :; do
  total=$(wc -l <"$workdir/todo" | tr -d ' ')
  [ "$done_count" -lt "$total" ] || break
  done_count=$((done_count + 1))
  name=$(sed -n "${done_count}p" "$workdir/todo")
  from=$(grep "^$name	" "$sources" | head -1 | cut -f2)
  install_name_tool -id "@executable_path/../Frameworks/$name" "$fw/$name" 2>/dev/null
  bundle_deps "$fw/$name" "$from" "@loader_path"
done

echo "macos_bundle_libs: bundled $done_count libraries"
