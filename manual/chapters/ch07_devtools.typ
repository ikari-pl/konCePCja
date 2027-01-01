#import "../template.typ": *
#set-chapter("Developer Tools")

= Developer Tools

#intro[
  konCePCja includes a full suite of developer tools --- a debugger, memory
  inspector, disassembler, and more --- modelled on modern emulator debug
  environments. Press #fkey[F12] to open them. This chapter tours the windows
  you will use most.
]

== Overview

#idx("DevTools")The developer tools open as a set of dockable windows over the
CPC display. The first time you press #fkey[F12], Registers, Disassembly and Stack open;
the rest are reached from the DevTools toolbar. Pressing #fkey[F12] again hides
them all, and the next time they come back as they were, also when a breakpoint
brings them up.

You can drag the windows out of the main window, onto another screen for example.
Linux desktops that use Wayland do not allow that: there the windows stay inside
the main window. Start the emulator with `SDL_VIDEODRIVER=x11 koncepcja` to move
them out. On every system they also stay inside with a renderer from the
_CPU --- Software Scalers_ group or one whose name ends in _(SDL)_; choose
_Direct_ or a CRT renderer to move them out.

#figure(image("../images/emulator-devtools.png", width: 95%), caption: [The developer tools in action: the toolbar across the top, with the live stack window over the running CPC display])

== Z80 registers

#idx("registers window")The registers window shows the live Z80 register file ---
#reg[AF], #reg[BC], #reg[DE], #reg[HL], the index registers, #reg[PC], and
#reg[SP] --- together with the individual flag bits. Values update as the machine
runs and can be edited while paused.

#figure(image("../images/devtools-registers.png", width: 70%), caption: [The Z80 registers window])

== Disassembly

#idx("disassembly")The disassembly window decodes memory into Z80 mnemonics
around the program counter, follows jumps and calls, and shows symbol labels when
a symbol file is loaded. Breakpoints can be toggled directly in the listing.
Scroll with the wheel or #fkey[Page Up] and #fkey[Page Down] to go anywhere in
memory; that turns _Follow PC_ off, and ticking it again returns to the program
counter.

Step through a paused program with the buttons in the window's menu bar, or with
these keys while a developer-tools window has the keyboard:

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey,
  inset: 5pt,
  [*Key*], [*Action*],
  [#fkey[F5]], [Run or pause the CPC],
  [#fkey[F7]], [Step in: run one instruction, entering calls],
  [#fkey[Shift+F7]], [Step over: run one instruction, and a whole call as one],
  [#fkey[Shift+F11]], [Step out: run until the current subroutine returns],
)

#figure(image("../images/devtools-disassembly.png", width: 75%), caption: [The disassembly window])

== Memory hex viewer

#idx("memory viewer")A hex/ASCII viewer over the full 64 KB address space, with
search and direct editing (poke). Click a byte and type its new value, or
double-click it, then press #fkey[Enter]. The viewer shows the RAM, also where a
ROM is paged in over it; tick _CPU view_ to see what the Z80 reads there instead.

#figure(image("../images/devtools-memory.png", width: 75%), caption: [The memory hex viewer])

== Stack

The stack window shows the bytes around #reg[SP], so you can watch calls and
returns as they happen.

== Breakpoints and watchpoints

#idx("breakpoints")Set execution breakpoints (optionally conditional, with pass
counts), memory watchpoints, and I/O breakpoints on port reads and writes. When
one fires, emulation pauses and the registers and disassembly update to the
breakpoint location.

#figure(image("../images/devtools-breakpoints.png", width: 70%), caption: [The breakpoints window, with execution, watchpoint, and I/O-breakpoint sections and a hit counter per entry])

== Symbols

Load a symbol file (with #cmd[--sym_file]) to show labels in the disassembler and
to refer to addresses by name.

== Video and audio state

#idx("video state")Dedicated windows expose the live state of the video hardware
(Gate Array palette, CRTC registers, screen mode) and the audio hardware (the
three PSG channels, the envelope generator, and any active DAC peripherals).

#figure(image("../images/devtools-video-state.png", width: 48%), caption: [The video-state window: the full CRTC register file (R0--R17) and the Gate Array's mode, ROM/RAM configuration, and selected pen])

#figure(image("../images/devtools-audio-state.png", width: 48%), caption: [The audio-state window: the three PSG channels with tone, volume, and noise settings, plus live waveform and envelope displays])

== Drive Sound Lab

#idx("Drive Sound Lab")Press F12 and choose *Hardware ▸ Drive Sound Lab*
to tune the motor hum, head clicks and tape hiss on a local machine. The two
volume sliders are the same ones you see in *Settings ▸ Audio*. Use *Copy
config line* to share the levels and tuning as one preset.

== Other windows

The toolbar also opens windows for the data-area map, disassembly export, the
ASIC (on Plus machines), the disc tools, the silicon-disc expansion, and session
recording (Chapter 12). The integrated Z80 assembler has its own chapter
(Chapter 8).

== Graphics finder

#idx("graphics finder")The graphics finder decodes raw memory as CPC pixels, so
you can locate sprites, fonts, and screen data by eye. Point it at an address,
set the screen mode (0, 1, or 2) and the width in bytes, and it renders that
region as a zoomable image. It can also encode edits back into memory, making it
a simple in-memory pixel editor. Like the memory viewer it shows the RAM unless
_CPU view_ is ticked.

#figure(image("../images/devtools-gfx-finder.png", width: 55%), caption: [The graphics finder: an address, screen mode, and byte-width, a paint palette, and the decoded pixels --- here showing screen memory at #port[\&C000]])

== Memory search

#idx("memory search")The memory search tool scans the full address space for a
pattern. You can search for #emph[hex] byte sequences, #emph[text] strings, or
#emph[assembly] (matching decoded instructions), with wildcards for unknown
bytes. Each hit is reported with its address and surrounding context --- the
disassembled instruction for an assembly search, or a hex dump otherwise.

== Pokes

#idx("pokes")The pokes system applies game cheats from `.pok` files. A poke file
lists named cheats (for example "infinite lives"), each a set of memory writes.
Apply a cheat to patch the running game and un-apply it to restore the original
bytes. No window loads these files: pokes are driven over IPC (Chapter 9).
#ipc-cmd[poke load] reads a file and #ipc-cmd[poke list] shows its cheats. Where
a cheat needs a value you choose --- a number of lives, say --- the list marks it
`[value-required]`, and you give the value when you apply it:
#ipc-cmd[poke apply 0 3 99]. #ipc-cmd[poke unapply] puts the old bytes back.

== A debugging session

To see how the windows work together, here is a typical investigation --- finding
where a program writes to the screen.

First, pause the machine (the menu, or #ipc-cmd[pause] over IPC) and open the
disassembly and memory windows. Suppose you want to catch every write to screen
memory, which lives at #port[\&C000]. Add a #emph[watchpoint] on that range, set
to trigger on writes:

```
wp add 0xC000 0x4000 w
```

Resume and let the program redraw. A write watchpoint stops the CPU
*after* the instruction that made the access. The program counter points
to the next instruction. An execution breakpoint stops
before the instruction at the chosen address runs.

Send `wait bp 5000` to collect the stop over IPC. Look for `WATCH=1`.
`WP_ADDR` identifies the byte, `WP_OLD` is its previous value and
`WP_VAL` is the value written. If the upper ROM is visible, use
`mem read 0xC000 16 --view=ram` to see the underlying screen bytes.
Substitute the address from the report to inspect another part of the
screen.

A full screen watchpoint can fire on every character BASIC prints.
Use `wp list` to find its index and `wp del 0` to remove it if the
index is 0. To catch a single instruction in a program you control,
try the six-byte example in Chapter 8. It shows why the stopped PC can
be several bytes beyond the start of the write.
