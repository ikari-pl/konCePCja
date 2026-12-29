#import "../template.typ": *
#set-chapter("Getting Started")

= Getting Started

#intro[
  This chapter takes you from nothing to a running Amstrad CPC: what konCePCja
  is, what you need, how to install it on your computer, and how to load your
  first piece of software. If you have already installed and launched the
  emulator, skip ahead to #emph[Loading Software] on page #pref(<sec-loading>).
]

== What is konCePCja?

#idx("konCePCja")konCePCja is an emulator of the Amstrad CPC range of 8-bit home
computers. The chips of a CPC are each simulated as a separate part, wired to
the others as they are on the real board, so software that depends on exact
timing --- demos, copy protection, raster tricks --- behaves as it does on a
real machine.

It runs on macOS, Linux, and Windows, and
emulates the whole classic CPC line as well as the Plus range:

- #idx("CPC 464")*CPC 464* --- cassette-based, 64 KB RAM
- *CPC 664* --- disc-based, 64 KB RAM
- *CPC 6128* --- disc-based, 128 KB RAM (the default)
- #idx("CPC 6128+")*CPC 6128+* --- the Plus machine, with ASIC hardware sprites,
  an enhanced palette, DMA sound channels, and cartridge support

What sets konCePCja apart from other CPC emulators is its emphasis on
inspection and automation: a full #idx("DevTools")developer-tools panel (see
#fkey[F12]), a scriptable TCP debugging interface, a telnet console, and an
emulated M4 Board with a web file manager. These power-user features are
documented in the later chapters.

== System Requirements

- *macOS* --- a Mac with Apple Silicon (M1 or newer) and macOS 13 (Ventura) or
  newer.
- *Windows* --- 64-bit Intel or AMD, ARM, or 32-bit Windows.
- *Linux* --- Debian 12 or newer, Ubuntu 22.04 or newer, or any distribution
  with glibc 2.35 or newer, on a 64-bit Intel, AMD or ARM processor.
- *Hardware* --- a few hundred megabytes of RAM and a graphics card that
  supports Metal (macOS), Vulkan (Linux) or Direct3D 12 (Windows). Without one
  konCePCja falls back to simpler drawing by itself.

== Installation

#idx("installation")Ready-made downloads for all three systems are on the
#link("https://github.com/ikari-pl/konCePCja/releases")[releases page]. You do
not need a compiler.

- *macOS* --- download `konCePCja.dmg`, open it, and drag konCePCja to
  Applications.
- *Windows* --- download `koncepcja-windows-x64.zip` (most PCs),
  `koncepcja-windows-ARM64.zip` (ARM PCs) or `koncepcja-windows-Win32.zip`
  (32-bit Windows), unpack it anywhere, and double-click `koncepcja.exe`.
- *Debian, Ubuntu and relatives* --- download the `.deb` for your processor
  (`amd64` for Intel and AMD, `arm64` for ARM) and install it with
  #cmd[sudo apt install ./koncepcja\_\*.deb]. konCePCja is then in the
  applications menu.
- *Other Linux distributions* --- download the `.AppImage` for your processor,
  make it executable with #cmd[chmod +x konCePCja-\*.AppImage], and run it.

Where this manual starts the program as `./koncepcja`, an installed `.deb` is
started as plain `koncepcja`, and on Windows it is `koncepcja.exe`.

== Building from source

You only need this section to change konCePCja or to run it on a system without
a download. The build needs a C++17 compiler, SDL3 (vendored as a git submodule
or supplied by your package manager), zlib, libPNG, and CMake. Always
clone with submodules:

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
```

#note[
  The `APP_PATH="$PWD"` argument shown below tells konCePCja where to look for
  its `koncepcja.cfg` configuration file at runtime. Without it, the emulator
  uses the current working directory. See Chapter 4 for configuration details.
]

=== macOS

Install the dependencies with Homebrew, build the vendored SDL3, then build the
emulator:

```
brew install zlib libpng cmake
scripts/build-sdl.sh
make ARCH=macos APP_PATH="$PWD" -j$(sysctl -n hw.ncpu)
./koncepcja
```

To produce a double-clickable application bundle (`.dmg`), run
#cmd[make ARCH=macos macos_bundle].

=== Linux

Install the build dependencies, then build SDL3 and the emulator:

```
sudo apt-get install g++ make pkg-config cmake \
  zlib1g-dev libpng-dev libjpeg-dev libcurl4-openssl-dev \
  libgl1-mesa-dev libegl1-mesa-dev libgles2-mesa-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev \
  libxi-dev libxss-dev libwayland-dev libxkbcommon-dev libdrm-dev \
  libgbm-dev libdecor-0-dev libasound2-dev libpulse-dev \
  libpipewire-0.3-dev libudev-dev libdbus-1-dev
scripts/build-sdl.sh
PKG_CONFIG_PATH=vendor/SDL/install/lib/pkgconfig \
  LD_LIBRARY_PATH=vendor/SDL/install/lib make APP_PATH="$PWD" -j$(nproc)
./koncepcja
```

If your distribution already ships SDL3 (Ubuntu 25.04 and later), you can skip
the submodule build:

```
sudo apt-get install libsdl3-dev
make APP_PATH="$PWD" -j$(nproc)
```

For a debug build use #cmd[make debug] (or `DEBUG=TRUE`).

=== Windows

The released program is built with Visual Studio 2022, CMake and vcpkg
(Microsoft's package manager for C++ libraries); `INSTALL.md` has the commands.
It also describes a build with MSYS2, which the project does not test.

== First Launch

Launch konCePCja with no arguments and it boots straight to the default machine
--- a CPC 6128 with 128 KB of RAM:

```
./koncepcja
```

You are greeted by the CPC firmware sign-on and the Locomotive BASIC prompt:

```
Amstrad 128K Microcomputer  (v3)
...
BASIC 1.1
Ready
```

#idx("Ready prompt")The word #cmd[Ready] followed by a flashing cursor means the
machine is waiting for a BASIC command. This is a fully working CPC: type
#cmd[PRINT "HELLO"] and press #fkey[RETURN] to see it respond.

#figure(image("../images/main-display.png", width: 78%), caption: [konCePCja at the Locomotive BASIC 1.1 prompt, ready for input])

Press #fkey[F1] at any time to open the in-emulator menu (it pauses emulation),
or #fkey[F12] to open the developer tools. The complete function-key reference
is in Chapter 2.

To start on a different machine --- for example the Plus --- override the model
on the command line (model `3` is the 6128+):

```
./koncepcja -O system.model=3
```

== Loading Software

#anchor(<sec-loading>)#idx("loading software")konCePCja loads the standard CPC
media formats. The quickest way is to pass a file on the command line, or drag
it onto the window. The #menu-path("Media") menu has a #emph[Load] entry for
each kind (discs also with #fkey[Cmd+O] on macOS, #fkey[Ctrl+O] elsewhere).

=== Disc images (DSK)

The most common format. Load and auto-run a disc in one step with the
#cmd[--autocmd] (`-a`) option:

```
./koncepcja -a 'run"game' game.dsk
```

Or load it and run by hand from BASIC with #cmd[run\"game].

=== Tape files (CDT / VOC)

Insert a tape image, then in BASIC select the tape, issue #cmd[LOAD\"\"], and
start playback with #fkey[F4] (tape play/pause):

```
|TAPE
LOAD""
```

=== Cartridge files (CPR)

Cartridges are a Plus-range feature. Pass a `.cpr` or `.xpr` file on the command line and
a 6128+ (#cfg-key[system.model] `= 3`) boots directly from the cartridge.

=== Snapshots (SNA)

A snapshot is a frozen machine state --- RAM, registers, and hardware --- that
resumes instantly. Load one from the command line or via
#menu-path("Media", "Load Snapshot..."); save the current state with #fkey[Shift+F3].

=== ZIP archives

konCePCja can also open a `.zip` archive containing CPC media (DSK, CDT, or SNA)
and load the appropriate file from inside it, so you do not have to unpack
downloads by hand.

== Command-line options

#idx("command-line options")Run #cmd[koncepcja --help] for the full list. The
following options can be combined unless they exit immediately.

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*Option*], [*Effect*],
  [`-a`, `--autocmd=<cmd>`], [Run a BASIC command once the CPC has booted],
  [`-B`, `--exit-on-break`], [Exit with status 1 when a breakpoint fires],
  [`-C`, `--connect=<port>`], [Open a window for an existing machine using its `ports.binary` number],
  [`-D`, `--debug`], [Show frame and audio timings in DevTools],
  [`-E`, `--exit-after=<spec>`], [Exit after emulated frames (`100f`) or elapsed time (`5s`, `3000ms`)],
  [`-F`, `--fps`], [Log the frame rate once a second],
  [`-H`, `--headless`], [Run without a window or sound output. IPC stays available],
  [`-h`, `--help`], [Print usage and exit],
  [`-L`, `--list-plugins`], [List renderer numbers and names, then exit],
  [`-c`, `--cfg_file=<file>`], [Use a specific configuration file],
  [`-i`, `--inject=<file>`], [Inject a binary into memory after boot],
  [`-o`, `--offset=<addr>`], [Injection address (default #port[0x6000])],
  [`-O`, `--override=<opt=val>`], [Override one config option (repeatable)],
  [`-s`, `--sym_file=<file>`], [Load symbols for the disassembler],
  [`-v`, `--verbose`], [Verbose logging],
  [`-V`, `--version`], [Show the version and exit],
)

So, for example, to boot a 6128+, inject a loader at #port[0x4000], and auto-run
a disc:

```
./koncepcja -O system.model=3 -i loader.bin -o 0x4000 -a 'run"game' game.dsk
```

== Troubleshooting

#idx("troubleshooting")*The build fails immediately, complaining about SDL.* You
almost certainly cloned without submodules. Either re-clone with
#cmd[git clone --recurse-submodules], or fetch them in place with
#cmd[git submodule update --init --recursive], then build the vendored SDL3 as
shown above (or install your distribution's `libsdl3-dev`).

*On macOS, the program crashes while reopening windows.* A crash
report that says `SIGBUS` alone does not identify the cause. Launch the
app with Shift held to skip window restoration. If that works, quit the app,
open Finder's Go to Folder and enter `~/Library/Saved Application State/`.
If present, move just `pl.ikari.koncepcja.savedState` to the Desktop and
try again. Keep the folder until you have confirmed the fix.

*The build finds SDL headers but fails at link time.* In the checkout you
are building, run `scripts/build-sdl.sh` and then rebuild konCePCja. On
macOS use `scripts/build-macos.sh`. When reporting a build error, include
the first compiler or linker error, your operating system and the command
you ran. The final line from `make` usually only names the target that failed.

*The window is black.* The graphics driver may not work with the default
renderer. Start once with the simplest one:

```
./koncepcja -O video.scr_style=11
```

If that helps, pick a renderer whose name ends in #emph[(SDL)] under
#menu-path("View", "Renderer") to keep it. A machine with no screen at all can
run #cmd[koncepcja --headless] (Chapter 9).

*A disc or tape image is rejected.* Malformed images are refused rather than
crashing the emulator; run with #cmd[--verbose] and look for an `ERROR` line
naming the problem.
