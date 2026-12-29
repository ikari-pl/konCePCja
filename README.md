<img alt="konCePCja logo" width="300" src="resources/koncepcja-logo.png" />

# konCePCja — Amstrad CPC Emulator

&copy; 2026 Cezar “ikari” Pokorski

https://github.com/ikari-pl/konCePCja

![Linux](https://github.com/ikari-pl/konCePCja/actions/workflows/linux.yml/badge.svg) ![Windows](https://github.com/ikari-pl/konCePCja/actions/workflows/msvc.yml/badge.svg) ![macOS](https://github.com/ikari-pl/konCePCja/actions/workflows/macos.yml/badge.svg)

<img width="100%" alt="konCePCja running the Batman Forever demo, with the DevTools docked around the CPC screen: registers, disassembly and breakpoints" src="doc/screenshots/main_window_devtools.png" />

## What is it?

konCePCja runs Amstrad CPC software on Linux, macOS and Windows. The CPC was
an 8-bit home computer sold from 1984; konCePCja imitates the CPC464, CPC664,
CPC6128 and the 6128 Plus, and plays the Plus Range cartridges, the GX4000
console’s games included.

It is for two kinds of people:

  * **If you want to play or revisit old software**, load a disc, tape or
    cartridge image and it runs unmodified, copy-protected originals included.
  * **If you write software for the CPC**, it comes with a full debugger, an
    assembler, disc tools, and a remote-control interface so your build
    scripts and tests can drive the machine without anyone at the keyboard.

Under both sits the same engine. The chips of a CPC are each simulated as a
separate part, wired to the others the way they are on the real board, and
stepped in units smaller than a microsecond. That is slower to write than the
usual shortcuts, but it means software that depends on exact timing (demos,
copy protection, raster tricks) behaves as it does on a real machine.

## Getting started

1. **Install it.** See [Installation](#installation) below. There are
   ready-made downloads for all three systems.
2. **Start it.** You get a CPC 6128 at its `Ready` prompt, as if you had just
   switched one on.
3. **Load something.** Drag a disc image onto the window, press
   **Cmd+O** (macOS) or **Ctrl+O** (Linux, Windows), or press **F1** and
   pick one of the Load buttons. From a terminal, `koncepcja game.dsk` does the same.
4. **Run it.** Type `cat` to list what is on the disc and `run"name` to start
   a program, exactly as on the real thing. Cartridges and snapshots start on
   their own. A cartridge needs a 6128 Plus: named on the command line it
   starts one for that run, otherwise pick the model in the Settings first.

A few keys worth knowing:

| Key | What it does |
|-----|--------------|
| F1 | Menu (pauses the CPC) |
| F2 | Fullscreen |
| F3 | Screenshot |
| F5 | Reset the CPC (run / pause while a DevTools window has the keyboard) |
| F9 | Speed limiter on/off (off = as fast as your computer allows) |
| F12 | DevTools: the debugger |
| Cmd+K / Ctrl+K | Command palette: type the name of anything to find it |
| F10 | Quit |

The [konCePCja manual](https://koncepcja.link/koncepcja_manual.html) explains
the windows, the settings and the scripting in full. New to the CPC itself? The
[CPCWiki User Manual](https://www.cpcwiki.eu/index.php/User_Manual) covers the
machine and its BASIC.

## What it emulates

### The machines

  * **CPC464, CPC664, CPC6128**, with 64 KB to 576 KB of RAM, or a 4 MB
    expansion (Yarek-compatible)
  * **6128 Plus**, with the Plus Range’s extra hardware: 16 hardware sprites,
    the 4096-colour palette, DMA sound channels and programmable raster
    interrupts. GX4000 cartridges run on it. The Plus behaviour is checked
    against photographs and measurements of real hardware
  * **A choice of video chip.** Amstrad fitted four different CRTC chips over
    the years (types 0 to 3) and some demos only work on one of them. You can
    pick which one your CPC has
  * **32 ROM slots** for expansion ROMs
  * **Power-on memory contents** you can choose: zeros, a pattern, random, or
    the scattered bits a real machine shows. Handy for catching a program
    that reads memory it never wrote

### Add-ons

  * **M4 Board** — the Wi-Fi/SD-card board. A folder on your computer stands
    in for the SD card, and the board’s web interface runs on
    `http://localhost:8080` (file browser, ROM management, reset and pause, a
    live picture of the screen). Works with `cpcxfer` and the M4 Board Android
    app
  * **Symbiface II** — IDE hard disc (backed by an `.img` file), a real-time
    clock and a PS/2 mouse
  * **Silicon Disc** — the 256 KB battery-backed RAM disc
  * **PicoGX** — the save channel of the PicoGX cartridge, so cartridge games
    that save their progress keep it
  * **Digiblaster** and **AmDrum** — the two 8-bit sound add-ons
  * **AMX Mouse**
  * **Light guns** — Amstrad Magnum Phaser and Trojan Light Phazer, aimed with
    your mouse
  * **Dobbertin SmartWatch** — a clock chip that reports your computer’s time
  * **RS-232 serial card**, with a terminal window
  * **HP 7470A pen plotter** on the serial port, with a live preview window
    and SVG export
  * **Printer port** — what the CPC prints is captured to a file
  * **Multiface II** — the “stop button” freezer
  * **Drive and tape sounds** — the motor hum, head clicks and loading
    screech, if you miss them

## Discs, tapes and cartridges

| Kind | Formats |
|------|---------|
| Discs | DSK (standard and extended), raw sector images |
| Discs, as magnetic flux | IPF, SCP, HFE, KryoFlux STREAM, A2R |
| Tapes | CDT, VOC |
| Cartridges | CPR |
| Snapshots | SNA (versions 1 to 3, the Plus and packed memory chunks included) |
| Archives | ZIP containing any of the above |

A *flux image* records the magnetic signal on the disc surface instead of the
decoded data. That is what keeps copy protection intact: weak bits, odd
timings and deliberately broken sectors survive. konCePCja reads these with
decoders of its own (no extra library to install), can write to them, and can
export a disc back to SCP or HFE.

Tools that come with it:

  * **Disc file browser** — list, extract, add and delete AMSDOS files on a
    disc image
  * **Sector editor** — read and write single sectors
  * **Disc formatting** — blank discs in standard CPC, IBM and custom formats
  * **Recording** — sound to WAV, the sound chip’s registers to YM chiptune
    files, video with sound to AVI, plus PNG frame sequences and animated GIFs
  * **Pokes** — game cheats in `.pok` format
  * **Session recording** — record everything you did and replay it later

Something missing? Open an issue to suggest it.

## The debugger (DevTools)

Press **F12**. A second toolbar appears with step and pause buttons and menus
for 19 tool windows. In *Docked* mode the windows tile into one workspace,
with ready-made Debug, IDE and Hardware layouts; you can save your own.

| Window | Description |
|--------|-------------|
| **Registers** | Z80 registers and flags, editable in place |
| **Disassembly** | Live disassembly that follows the program counter, with your symbol names |
| **Memory Hex** | Hex editor |
| **Stack** | The stack, with a guess at which entries are return addresses |
| **Breakpoints & Watchpoints & IO** | One table for all three kinds of stop |
| **Symbols** | Symbol table; loads and saves `.sym` files |
| **Data Areas** | Mark ranges as bytes, words or text so they are not disassembled as code |
| **Disasm Export** | Save a range of disassembly as a source file |
| **Assembler** | Write Z80 assembly and put it straight into memory |
| **Assembly Reference** | Searchable table of every Z80 opcode (1268 of them) |
| **Graphics Finder** | Look for sprites and screens in memory, in any of the three screen modes; paint on them |
| **Video State** | Live CRTC and Gate Array registers |
| **Audio State** | Live sound chip registers with an oscilloscope |
| **ASIC Registers** | Plus hardware: sprites, DMA channels, palette, interrupts |
| **Disc Tools** | Formatting, file browser, sector view |
| **Silicon Disc** | Manage the RAM disc: clear, save, load |
| **Drive Sound Lab** | Tune the drive and tape sounds |
| **Session Recording** | Record and replay sessions |
| **Recording Controls** | Playback transport with a progress bar |

What the debugger can do:

  * **Breakpoints** with conditions (`if A > #10 and peek(HL) = #C9`) and
    pass counts
  * **Watchpoints** — stop when a memory address or range is read, written,
    or both
  * **IO breakpoints** — stop when the program talks to a hardware port
  * **Step in, over, out, and run-to** — by whole subroutine, not only one
    instruction at a time
  * **Expressions** in WinAPE’s syntax: registers, `peek()`, `ay()`, `crtc()`,
    bitwise operators
  * **Timers** — measure how long a stretch of code takes, in CPU cycles
  * **Memory search** — hex patterns with `??` wildcards, text, or
    instructions (`ld (*),hl`)
  * **Instruction trace** — a rolling record of what the CPU just executed,
    which you can save to a file
  * **Memory views** — what the CPU sees, what a write would hit, or the raw
    RAM banks behind the ROMs

### How fast versus how observable: run tiers

Simulating every pin on every cycle is exact but costs speed, and most of the
time nobody is looking. So the machine has *run tiers*. **Auto**, the default,
runs at full speed and switches itself to cycle-by-cycle observation the
moment you set a breakpoint or watchpoint. You can also pin a tier yourself
(**Fast**, **Wake**, **Soldered**, or **Faithful**, which observes everything
all the time) with Shift+F9, the Machine menu, or the `tier` command.

Whatever the tier, runs are repeatable: the same inputs give byte-for-byte
the same result every time.

## Scripting and remote control

Almost everything the windows can do is also available over a network
connection on your own computer, so a script can do it too (the Drive Sound
Lab’s controls are an exception). That is how the project tests
itself, and it is what makes konCePCja useful in a build pipeline: assemble
your program, load it, run it to a breakpoint, compare a screenshot.

  * **Text commands** on port 6543. Plain lines of text, one command each;
    `help` lists them all. Reference:
    [docs/ipc-protocol.md](docs/ipc-protocol.md)
  * **A text console** on port 6544. It shows what the CPC prints and types
    what you send, like a terminal plugged into the CPC (`nc localhost 6544`)
  * **Headless mode** (`--headless`) — no window and no sound device, for
    servers and CI. There is also a build with no user interface compiled in
    at all (`make KONCPC_MODERN_UI=0`)
  * **Typing, keys, joysticks, mouse** — all scriptable, with `~KEY~` names
    for special keys
  * **Exact stepping** — advance by a number of frames or instructions
  * **Checksums** of the screen, memory ranges and registers, for tests that
    should not depend on a picture
  * **Triggers** — run a command when the program reaches an address, writes
    to memory, or every so many frames
  * **Exit control** — `--exit-after`, `--exit-on-break` and `quit`, so a
    scripted run ends on its own with a meaningful exit code

For example, type in and run a BASIC program from a shell:

```bash
echo 'wait vbl 150'                          | nc -w 10 localhost 6543
echo 'input type 10 print "hello"~RETURN~'   | nc -w 2 localhost 6543
echo 'autotype run~RETURN~'                  | nc -w 2 localhost 6543
echo 'step frame 300'                        | nc -w 20 localhost 6543
echo 'screenshot /tmp/hello.png'             | nc -w 2 localhost 6543
```

`wait vbl` gives the CPC time to start and `step frame` the time to type and run
the program; both leave it paused, and `run` sets it going again.

If 6543 is already taken, konCePCja picks the next free port and prints the
ones it chose when it starts.

### Running the window and the machine separately

`koncepcja --connect <port>` opens the window without a CPC inside it and
shows a CPC that is running in another konCePCja process, for example a
headless one. You see its picture, your keyboard and joystick go to it, and
the Registers, Disassembly, Memory, Stack, Breakpoints and Symbols windows
work on it, stepping included.

This is new and not finished: loading media, the settings and the other
DevTools windows are greyed out in a connected window, and the mouse and
light gun are not passed on yet.

It is built on a binary protocol on port 6545, open to your own tools too.
Up to 8 programs can connect at once (one in control, the rest watching), and
they are told about breakpoint hits, pauses and media changes as they happen.
Every frame of video is also shared through memory, so a viewer does not have
to ask for it. There is a C++ client library (`src/kcpc/kcpc_client.h`) and a
Python one (`test/integrated/kcpc/`); the specification is in
[docs/protocol/kcpc-binary-v1.md](docs/protocol/kcpc-binary-v1.md).

## The interface

  * **Two window styles** — Classic (floating windows) or Docked
  * **Status bar** with drive lights, tape controls and the names of what is
    loaded
  * **Command palette** (Cmd+K / Ctrl+K)
  * **Virtual keyboard** — usable with a joystick alone, so you can play from
    the sofa
  * **Joystick emulation** — play joystick games from the keyboard, or map a
    real joystick to CPC keys
  * **Keyboard layouts** — English, French or Spanish CPC; a positional mode
    that maps keys by where they sit, not what is printed on them; and
    press-a-key rebinding
  * **Picture** — scanlines, CRT-style shaders, and a fallback renderer for
    computers whose graphics card cannot be used
  * **Configuration profiles** — named sets of settings you can switch between

## Installation

All downloads are on the
[releases page](https://github.com/ikari-pl/konCePCja/releases).

### macOS

Download `konCePCja.dmg`, open it and drag konCePCja to Applications. It
needs a Mac with Apple Silicon (M1 or newer) and macOS 13 (Ventura) or newer.
There is no download for Intel Macs; [INSTALL.md](INSTALL.md) says how to build
from source.

### Windows

Run the installer for your PC to install konCePCja for your account. When a
new release appears in the top bar, choose **Install update** to download it.
WinSparkle checks the installer’s signature before it runs.

For a portable copy, unpack the ZIP anywhere and double-click
`koncepcja.exe`. Its update notice opens the release page.

| PC | Installer | Portable ZIP |
|---|---|---|
| 64-bit Intel or AMD | `koncepcja-windows-x64-setup.exe` | `koncepcja-windows-x64.zip` |
| ARM64 (Snapdragon and similar) | `koncepcja-windows-ARM64-setup.exe` | `koncepcja-windows-ARM64.zip` |
| 32-bit Windows | `koncepcja-windows-Win32-setup.exe` | `koncepcja-windows-Win32.zip` |

You need Windows 10 or later: nothing older is tested. Files and folders whose
names have letters outside plain English (`Żółw.dsk`, `C:\Users\José`) need
Windows 10 version 1903 or newer.

Your settings are kept in `%APPDATA%\konCePCja\koncepcja.cfg`, so unpacking a
new version over the old one does not reset them. Settings an older version
saved next to `koncepcja.exe` are read and copied there. To keep the settings
with the program instead (on a USB stick), start it with
`koncepcja.exe -c koncepcja.cfg`.

### Linux

Pick one:

| File | For | How |
|---|---|---|
| `koncepcja_<version>-1_amd64.deb` (Intel/AMD PCs), `koncepcja_<version>-1_arm64.deb` (ARM, e.g. Raspberry Pi 4/5 with a 64-bit OS) | Debian 12 or newer, Ubuntu 22.04 or newer, and distributions built on them (Linux Mint, Pop!_OS, Raspberry Pi OS 64-bit, …) | `sudo apt install ./koncepcja_<version>-1_amd64.deb`, then start konCePCja from the applications menu or type `koncepcja` |
| `konCePCja-<version>-x86_64.AppImage`, `konCePCja-<version>-aarch64.AppImage` | Any other distribution (Fedora, Arch, openSUSE, …) with glibc 2.35 or newer, or when you don’t want to install anything | `chmod +x konCePCja-*.AppImage` and run it. Nothing is installed; deleting the file removes it |
| `koncepcja-v<version>.tar.bz2` | Building it yourself | See [INSTALL.md](INSTALL.md) |

To keep the settings you change in the app, give yourself a config file of
your own first (otherwise konCePCja tries to save into a file it cannot
write):

```
mkdir -p ~/.config/koncepcja
cp /etc/koncepcja.cfg ~/.config/koncepcja/      # .deb
touch ~/.config/koncepcja/koncepcja.cfg         # AppImage
```

### From source

```
git clone --recurse-submodules https://github.com/ikari-pl/konCePCja.git
cd konCePCja
make APP_PATH="$PWD"
./koncepcja
```

[INSTALL.md](INSTALL.md) has the full instructions for each system, including
what to install first.

> **Note:** A plain `make` without `APP_PATH` produces a debug-oriented build that looks for `koncepcja.cfg` in the current working directory, not next to the executable. Set `APP_PATH` to get the documented behaviour.

## Command line

`koncepcja --help` lists every option and is always current. Some common ones:

```bash
koncepcja game.dsk                      # load a disc
koncepcja -a 'run"game' game.dsk        # load it and type run"game for you
koncepcja -O system.model=3 game.cpr    # as a 6128 Plus, with a cartridge
koncepcja --headless                    # no window; drive it over the network
```

The [manual page](https://htmlpreview.github.io/?https://github.com/ikari-pl/konCePCja/blob/master/doc/man.html)
explains the older options in more depth, but it predates `--headless`,
`--exit-after` and `--connect`.

## How well is it tested?

More than 2,600 unit tests in 340 groups run on every change, on Linux, macOS
and Windows, along with end-to-end tests that start the real program and
drive it over its remote-control interface. The specifications the chips are
built from are in [`docs/hardware/`](docs/hardware/), with the sources for
each claim.

## License

konCePCja is a clean, hardware-inspired emulator authored from silicon
behaviour, not based today on any other. Its source is distributed under
the terms of the **[konCePCja Source License 1.0.0](LICENSE.md)** — a
source-available license based on PolyForm Internal Use 1.0.0 with an added
Personal & Hobby Use grant. In short: you may read, use, and modify the source
for any personal, hobby, or internal purpose — **including using it as a tool to
create your own works, commercial or not** — but you may not redistribute the
software or publish your own forks/builds of it. See [`LICENSE.md`](LICENSE.md)
for the exact terms and [`NOTICE.md`](NOTICE.md) for the provenance statement and
third-party attributions.

Third-party components are vendored under their own (permissive) licenses in
`vendor/` — see [`vendor/README.md`](vendor/README.md) and
[`NOTICE.md`](NOTICE.md).

The bundled ROM images in `rom/` are &copy; Amstrad plc and Locomotive Software
Ltd, redistributed with permission and **not** covered by the source license
above. Amstrad have kindly given their permission for the redistribution of
their copyrighted material but retain that copyright. See
[`rom/ROM-LICENSE.txt`](rom/ROM-LICENSE.txt) for full details including the
Multiface II ROM.

## Contributors

konCePCja is written by Cezar “ikari” Pokorski, with thanks to:

  * **[ASiC666](https://github.com/asic79)** — hardware tests and measurements
    on the GX4000 and PicoGX, more accurate Plus graphics, DMA and Z80 timing,
    and improvements to AY sound, cartridge saves, snapshots, power-on state
    and debugger watchpoints
  * **[lmkz](https://github.com/lmkz)** — the trace file interface in
    DevTools, and Windows build fixes

### Honourable users

  * **François Chesnay** (Stanford) — the first person outside the project
    to use konCePCja, and the reason several of its scripting features exist.
    He is building a reinforcement-learning benchmark on it, in the spirit of
    the Atari Learning Environment: CPC games that learning programs play
    through the remote-control interface

Using konCePCja for something interesting? Open an issue and say so.

## Contributing

Contributions are welcome. Because the project is source-available (the license
grants use and modification but not distribution), contributions are accepted
under the terms in [`CONTRIBUTING.md`](CONTRIBUTING.md): open an
issue or submit a PR with a `Signed-off-by` line certifying the
[Developer Certificate of Origin](CONTRIBUTING.md) and granting the project the
right to use your contribution.
