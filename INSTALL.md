This file is about building konCePCja yourself. Ready-made downloads for all
three systems are on the
[releases page](https://github.com/ikari-pl/konCePCja/releases); how to use the
emulator is in the [manual](https://koncepcja.link/koncepcja_manual.html).

# Prerequisites

You will need the following to successfully compile an executable:

  * A C++17 compiler: GCC, Clang, or Visual Studio 2022 on Windows
  * [SDL3](https://libsdl.org/) — vendored as a git submodule, or installed via your package manager
  * [zLib](http://www.gzip.org/zlib/)
  * [libPNG](http://libpng.org/pub/png/libpng.html)
  * CMake (to build the vendored SDL3)

# Compiling

## Linux

Install the build dependencies (Debian, Ubuntu and relatives; the list is the
one in `debian/control`). The window, sound and joystick packages matter: SDL
leaves out, without an error, each kind of sound whose package is missing.

```
sudo apt-get install g++ make pkg-config cmake \
  zlib1g-dev libpng-dev libjpeg-dev libcurl4-openssl-dev \
  libgl1-mesa-dev libegl1-mesa-dev libgles2-mesa-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev \
  libxi-dev libxss-dev libwayland-dev libxkbcommon-dev libdrm-dev \
  libgbm-dev libdecor-0-dev libasound2-dev libpulse-dev \
  libpipewire-0.3-dev libudev-dev libdbus-1-dev
```

Clone and build:

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
scripts/build-sdl.sh
PKG_CONFIG_PATH=vendor/SDL/install/lib/pkgconfig LD_LIBRARY_PATH=vendor/SDL/install/lib make APP_PATH="$PWD" -j$(nproc)
./koncepcja
```

`scripts/build-sdl.sh` applies the project's fixes to the vendored SDL3
(`vendor/sdl-patches/`), builds it and installs it in `vendor/SDL/install`,
where the makefile looks for it.

Or, if your distribution ships `libsdl3-dev` (Ubuntu 25.04+):

```
sudo apt-get install libsdl3-dev
make APP_PATH="$PWD" -j$(nproc)
```

### Build options

 * `DEBUG=TRUE` or `make debug` — debug build
 * `SANITIZE=address,undefined` — a checking build, slower, that stops at memory errors and undefined behaviour (`make SANITIZE=address,undefined test_runner`, then `scripts/unit-test-shards.sh`)
 * `APP_PATH=<path>` — where konCePCja looks for `koncepcja.cfg` at runtime (without this, it uses the current working directory)

### Ready-made Linux packages

Every release carries these Linux files (see the README's *Installation*
for which one to pick):

| File | What it is | Runs on |
|---|---|---|
| `koncepcja_<version>-1_amd64.deb`, `..._arm64.deb` | Debian package | Debian 12 (bookworm) and newer, Ubuntu 22.04 (jammy) and newer |
| `konCePCja-<version>-x86_64.AppImage`, `...-aarch64.AppImage` | One self-contained file | Any distribution with glibc 2.35 or newer |
| `koncepcja-v<version>.tar.bz2` | The source, vendored SDL3 included | Build it yourself (this file) |

Both packages are built on Ubuntu 22.04, the oldest of the supported
systems (a Linux binary runs on the glibc it was built against and any
newer one, never an older one). Before a release gets them, CI installs and
runs each one on clean Debian 12, Debian 13, Ubuntu 22.04 and Ubuntu 24.04,
on both architectures (`.github/workflows/linux-packages.yml`).

### Building the Debian/Ubuntu package

The recipe in `debian/` builds a `koncepcja` package: it compiles the vendored
SDL3 first and ships it privately under `/usr/lib/koncepcja` (libjpeg-turbo
is linked statically, since its soname differs between Debian and Ubuntu),
installs the
binary, man page, `/etc/koncepcja.cfg`, `/usr/share/koncepcja/{resources,rom}`,
a desktop entry and icons. Install the build tools plus the `Build-Depends`
listed in `debian/control` (`mk-build-deps` from `devscripts` does it), then,
from a checkout with submodules:

```
sudo apt-get install dpkg-dev debhelper devscripts equivs fakeroot
sudo mk-build-deps -i -r debian/control
make deb_pkg    # release/linux-packages/koncepcja_<version>-1_<arch>.deb
```

`make deb_pkg` stamps `debian/changelog` with the release version
(`make debian-changelog`) and runs `dpkg-buildpackage -us -uc -b`.
Build on the oldest system you want the package to install on.

`make distrib` produces the same tree as a source package under
`release/koncepcja-linux/koncepcja-<version>/` (vendored SDL3 sources
included), from which `dpkg-buildpackage` also works.

### Building the AppImage

From a checkout with submodules, with the same build dependencies installed
(plus `curl`):

```
make appimage   # release/linux-packages/konCePCja-<version>-<arch>.AppImage
```

`scripts/appimage/build-appimage.sh` builds the vendored SDL3 and the
emulator, then bundles them with linuxdeploy and appimagetool, which it
downloads at pinned versions and checks against pinned SHA-256 sums.

The licence lets you build these for your own machines; it does not permit
redistributing them.

## macOS

Install dependencies via Homebrew:

```
brew install zlib libpng cmake
```

Clone and build:

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
scripts/build-macos-deps.sh
scripts/build-sdl.sh
make ARCH=macos APP_PATH="$PWD" -j$(sysctl -n hw.ncpu)
./koncepcja
```

To build a `.dmg` bundle:

```
make ARCH=macos macos_bundle
```

The image's designed window needs Python 3.11 or later as `python3`, and the
first build downloads a small tool from PyPI. `KONCPC_DMG_PLAIN=1` in front of
the command needs neither and leaves the background out.

The build targets macOS 13 (Ventura) and later: the makefile exports
`MACOSX_DEPLOYMENT_TARGET=13.0` (override it on the `make` line) and the
bundle's `LSMinimumSystemVersion` is read back from the binary.
`scripts/build-sdl.sh` builds SDL3 for the same variable's version: every
library in the bundle must run on that version too, and
`test/integrated/macos_package_smoke.sh` fails a disk image that holds one
built for a newer macOS.

The build is for the kind of Mac it runs on: the released app is for Apple
Silicon only, and the same steps on an Intel Mac make an Intel program (not
tested by the project).

`scripts/build-macos-deps.sh` builds the two image libraries the app links,
libpng and libjpeg-turbo, from pinned and checksummed release tarballs, static
and for `MACOSX_DEPLOYMENT_TARGET`, into `vendor/macos-deps/install`. When that
directory is there the makefile links them from it instead of Homebrew's
(which are built for the macOS that installed them, and would stop the bundle
loading on 13). Without it a development build uses Homebrew's libpng and
jpeg-turbo; a release build (`KONCPC_RELEASE_BUILD=1`) stops and names the
script. zlib and libcurl are macOS's own.

## Windows (Visual Studio)

This is how the released program is built (`.github/workflows/msvc.yml`). You
need Visual Studio 2022 with "Desktop development with C++", which brings CMake
and Git, and [vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started),
which builds the libraries listed in `vcpkg.json`. In a "Developer PowerShell
for VS 2022", with `VCPKG_ROOT` set to your vcpkg folder:

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
cmake -B build -G "Visual Studio 17 2022" -A x64 -DWITH_JPEG=ON `
  "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build --config Release --target koncepcja
build\Release\koncepcja.exe
```

For the other two: `-A Win32` with `x86-windows-static`, or `-A ARM64` with
`arm64-windows-static`. CMake patches and builds SDL3 itself.

## Windows (MSYS2, not tested)

The makefile also has a MinGW build. The project's automatic builds do not cover
it, so it may need fixing. Install [MSYS2](https://www.msys2.org), open the
**MINGW64** shell and install the dependencies:

```
pacman -S git make zip mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake \
  mingw-w64-x86_64-libpng mingw-w64-x86_64-zlib \
  mingw-w64-x86_64-pkg-config mingw-w64-x86_64-sdl3
```

Clone and build:

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
make ARCH=win64 -j4
./koncepcja.exe
```

For 32-bit (i686), SDL3 must be built from source as there is no MSYS2 package:

```
# In a MINGW32 shell
pacman -S mingw-w64-i686-gcc mingw-w64-i686-cmake \
  mingw-w64-i686-libpng mingw-w64-i686-zlib mingw-w64-i686-pkg-config
scripts/build-sdl.sh -G "MSYS Makefiles"
PKG_CONFIG_PATH=vendor/SDL/install/lib/pkgconfig make ARCH=win32 -j4
```

# IPF and other flux disk images

Nothing extra to install. konCePCja reads [IPF](http://softpres.org/glossary:ipf),
SCP, HFE, KryoFlux STREAM and A2R images with decoders of its own; the
CAPS/IPF library that older versions needed is no longer used.

# Using the emulator

Press **F1** for the main menu.

Command line flags: `koncepcja --help`

The **Media** menu loads discs, tapes, cartridges and snapshots, makes a new
empty disc, and saves discs and snapshots.

By default konCePCja emulates a CPC 6128. To see what is on a disk loaded in drive A, type `cat`. To start a program, type `run"program`.

More resources: [CPCWiki User Manual](https://www.cpcwiki.eu/index.php/User_Manual)
