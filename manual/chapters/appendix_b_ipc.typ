#import "../template.typ": *
#set-appendix(2, "IPC Command Reference")

= IPC Command Reference

#idx("IPC command reference")Use the `ipc` port in the startup manifest
(Chapter 9). Send `commands` for the names in your build and `help` for
a list by category. For a detailed explanation, send `help` followed by
a command name, for example `help disk`.

In this appendix, replace angle brackets with a value, omit optional
arguments in square brackets when you do not need them, and choose one
alternative at each vertical bar. The full command at the start of a line
includes the group name. Replies begin with `OK` for success or `ERR`
followed by a number and a reason.

== Connection and emulator state

#block(breakable: false)[
#idx("help (IPC)")*help* #h(4pt) Ask for usage and examples for one group.
Use `commands` when you only need the list of names.

`help [command]`\
`commands`
]

#block(breakable: false)[
#idx("ping (IPC)")*ping* #h(4pt) Check the connection. Expect OK pong.

`ping`
]

#block(breakable: false)[
#idx("version (IPC)")*version* #h(4pt) Read the version and the port that answered.

`version`
]

#block(breakable: false)[
#idx("gui (IPC)")*gui* #h(4pt) Check gui=1 for a window or gui=0 for headless operation.

`gui`
]

#block(breakable: false)[
#idx("telnet (IPC)")*telnet* #h(4pt) Find the text console port and whether a client is connected.

`telnet status`
]

#block(breakable: false)[
#idx("status (IPC)")*status* #h(4pt) Inspect machine state or the drives.

`status`\
`status drives`
]

#block(breakable: false)[
#idx("metrics (IPC)")*metrics* #h(4pt) Read the last second of frame, CPU and audio timings.

`metrics`
]

#block(breakable: false)[
#idx("plugins (IPC)")*plugins* #h(4pt) List renderer numbers for video.scr_style.

`plugins`
]

#block(breakable: false)[
#idx("tier (IPC)")*tier* #h(4pt) Read policy and effective tier. Set auto to let the emulator choose.

`tier [get|status]`\
`tier set auto|fast|wake|soldered|faithful`
]

#block(breakable: false)[
#idx("update (IPC)")*update* #h(4pt) Check starts a background request. Poll status until checking ends. Disabled builds return ERR 409 updates-off.

`update status|check`
]

#block(breakable: false)[
#idx("disconnect (IPC)")*disconnect* #h(4pt) Close just this connection. The server ignores any later commands on the same line.

`disconnect`
]

#block(breakable: false)[
#idx("quit (IPC)")*quit* #h(4pt) Exit the process with a status code. Save changes first because scripted quit skips the unsaved-disc prompt.

`quit [code]`
]

== Machine control and stops

#block(breakable: false)[
#idx("pause (IPC)")*pause* #h(4pt) Stop the CPU. The debugger and socket remain usable.

`pause`
]

#block(breakable: false)[
#idx("run (IPC)")*run* #h(4pt) Continue from the current program counter.

`run`
]

#block(breakable: false)[
#idx("reset (IPC)")*reset* #h(4pt) Restart the CPC. Use `--no-resume` to keep it stopped.

`reset [--no-resume]`
]

#block(breakable: false)[
#idx("step (IPC)")*step* #h(4pt) Step instructions or frames, step over a call, return from a routine or run to an address. The machine stops again.

`step in [N]`\
`step over [N]`\
`step out`\
`step to <addr>`\
`step frame [N]`
]

#block(breakable: false)[
#idx("wait (IPC)")*wait* #h(4pt) Wait for the program counter, a masked byte, a breakpoint or a frame count. Timeouts are in milliseconds.

`wait pc <addr> [timeout]`\
`wait mem <addr> <val> [mask] [timeout]`\
`wait bp [timeout]`\
`wait vbl <N> [timeout]`
]

#block(breakable: false)[
#idx("bp (IPC)")*bp* #h(4pt) Set an execution breakpoint. Give an address to remove it.

`bp list`\
`bp add <addr> [if <expr>] [pass <N>]`\
`bp del <addr>`\
`bp clear`
]

#block(breakable: false)[
#idx("wp (IPC)")*wp* #h(4pt) Watch a memory range. Choose reads, writes or both. Use the index from wp list to remove one.

`wp add <addr> [len] [r|w|rw] [if <expr>] [pass <N>]`\
`wp del <index>`\
`wp list`\
`wp clear`
]

#block(breakable: false)[
#idx("iobp (IPC)")*iobp* #h(4pt) Stop on a port access. For example, iobp add 7FXX out watches Gate Array writes.

`iobp add <port> [mask] [in|out|both] [if <expr>]`\
`iobp del <index>`\
`iobp list`\
`iobp clear`
]

#block(breakable: false)[
#idx("event (IPC)")*event* #h(4pt) Run a command on a trigger. The reply gives an id for event off. A once event removes itself after firing.

`event on <trigger> <command>`\
`event once <trigger> <command>`\
`event off <id>`\
`event list`
]

#block(breakable: false)[
#idx("timer (IPC)")*timer* #h(4pt) Inspect or clear debug timers.

`timer list`\
`timer clear`
]

#block(breakable: false)[
#idx("trace (IPC)")*trace* #h(4pt) Capture instruction history or step a fixed instruction count. A trace dump writes to the emulator’s filesystem.

`trace <n>`\
`trace on [buffer_size]`\
`trace off`\
`trace dump <path>`\
`trace on_crash <path>`\
`trace status`\
`trace <n>`
]

== Registers, RAM and code

#block(breakable: false)[
#idx("regs (IPC)")*regs* #h(4pt) Read all CPU registers or select a chip. regs ga includes the RAM mapping, screen mode and palette.

`regs`\
`regs crtc|ga|psg|asic`
]

#block(breakable: false)[
#idx("reg (IPC)")*reg* #h(4pt) Read or set one register. reg get PC returns a four-digit hexadecimal address. HALT is read-only.

`reg get <name>`\
`reg set <name> <value>`
]

#block(breakable: false)[
#idx("asic (IPC)")*asic* #h(4pt) Inspect Plus sprite, palette and DMA state.

`asic sprite <0-15>`\
`asic palette`\
`asic dma [<0-2>]`
]

#block(breakable: false)[
#idx("mem (IPC)")*mem* #h(4pt) Read the CPU view by default. Use `--view=ram` for RAM beneath ROM and `--bank=N` for a physical page. A write takes pairs of hexadecimal digits.

`mem read|cpu-read <addr> <len> [--view=read|ram] [--bank=N] [ascii]`\
`mem write|cpu-write <addr> <hex>`\
`mem fill <addr> <len> <hex>`\
`mem compare <a> <b> <len> [--view=read|ram]`\
`mem find hex|text|asm <start> <end> <pattern> [--view=read|ram]`
]

#block(breakable: false)[
#idx("search (IPC)")*search* #h(4pt) Find bytes, text or assembly in memory. In hex patterns ?? matches one byte.

`search hex <pattern> [--view=read|ram]`\
`search text <string> [--view=read|ram]`\
`search asm <instruction>`
]

#block(breakable: false)[
#idx("hash (IPC)")*hash* #h(4pt) Compare CRC32 values for a frame, registers or a byte range. The legacy `hash vram` returns the frame checksum alone. Pause first for repeatable results.

`hash frame`\
`hash vram`\
`hash mem <addr> <len>`\
`hash regs`
]

#block(breakable: false)[
#idx("stack (IPC)")*stack* #h(4pt) Inspect words at the current stack pointer.

`stack [depth]`
]

#block(breakable: false)[
#idx("disasm (IPC)")*disasm* #h(4pt) Decode instructions, follow a target, find references or export a range. Count means instructions.

`disasm <addr> <count> [--symbols]`\
`disasm follow <addr>`\
`disasm refs <addr>`\
`disasm export <start> <end> [path] [--symbols]`
]

#block(breakable: false)[
#idx("data (IPC)")*data* #h(4pt) Label a range as bytes, words or text for disassembly.

`data mark <start> <end> <bytes|words|text> [label]`\
`data clear <addr|all>`\
`data list`
]

#block(breakable: false)[
#idx("sym (IPC)")*sym* #h(4pt) Load a symbol file or manage individual names. Lookup accepts either a name or an address.

`sym load <path>`\
`sym add <addr> <name>`\
`sym del <name>`\
`sym list [filter]`\
`sym lookup <addr_or_name>`
]

#block(breakable: false)[
#idx("asm (IPC)")*asm* #h(4pt) Provide source as text or a file. Assemble it, then inspect errors and symbols.

`asm text <source>`\
`asm load <path>`\
`asm assemble`\
`asm errors|symbols|source`
]

#block(breakable: false)[
#idx("poke (IPC)")*poke* #h(4pt) Read a poke file and select a game and patch. Save a snapshot before changing RAM.

`poke load <path>`\
`poke list`\
`poke apply <game> <poke|all> [value]`\
`poke unapply <game> <poke>`\
`poke write <addr> <val>`
]

== Media and peripherals

#block(breakable: false)[
#idx("load (IPC)")*load* #h(4pt) Load a file by extension. Quote a filename containing spaces.

`load <file>`
]

#block(breakable: false)[
#idx("snapshot (IPC)")*snapshot* #h(4pt) Save or restore a machine snapshot. Use a separate filename for each checkpoint.

`snapshot save <path>`\
`snapshot load <path>`
]

#block(breakable: false)[
#idx("disk (IPC)")*disk* #h(4pt) Work on a copy before formatting, deleting or replacing files. Save the mounted image to keep your edits.

`disk formats`\
`disk format <A|B> <format>`\
`disk new <path> [format] [sector|flux] [--force]`\
`disk status|eject <A|B>`\
`disk save <A|B> <path> [dsk|scp|hfe]`\
`disk ls|info <A|B>`\
`disk cat|rm <A|B> <file>`\
`disk get <A|B> <file> <path>`\
`disk put <A|B> <path> [file] [auto|basic|binary|ascii]`\
`disk sector info <drive> <track> <side>`\
`disk sector read <drive> <track> <side> <id>`\
`disk sector write <drive> <track> <side> <id> <hex>`
]

#block(breakable: false)[
#idx("tape (IPC)")*tape* #h(4pt) Control the transport, seek to a block or choose a live input channel.

`tape play|stop|rewind|eject|status`\
`tape seek <block>`\
`tape volume [0-100]`\
`tape linein on [left|right|mix]`\
`tape linein off`

A cassette plays in real time, so `tape linein on` needs a speed of 4 and
answers `ERR 409 speed-not-real-time` at any other. Changing the speed stops
a live input.
]

#block(breakable: false)[
#idx("cart (IPC)")*cart* #h(4pt) Read presence, selected block, bank count and cartridge filename.

`cart status`
]

#block(breakable: false)[
#idx("rom (IPC)")*rom* #h(4pt) List slots or load, unload and inspect an expansion ROM.

`rom list`\
`rom load <slot> <path>`\
`rom unload <slot>`\
`rom info <slot>`
]

#block(breakable: false)[
#idx("sdisc (IPC)")*sdisc* #h(4pt) Inspect or transfer the Silicon Disc contents. Clearing discards its data.

`sdisc status`\
`sdisc clear`\
`sdisc save <path>`\
`sdisc load <path>`
]

#idx("m4 (IPC)")*m4* #h(4pt) Inspect the virtual SD card, Wi-Fi setting, web server and port mappings.

`m4 status`\
`m4 ls`\
`m4 cd <path>`\
`m4 reset`\
`m4 wifi [0|1]`\
`m4 http [start|stop|status]`\
`m4 ports`\
`m4 port set/del <cpc> [host]`

#block(breakable: false)[
#idx("serial (IPC)")*serial* #h(4pt) Inspect the serial interface. Send a byte or a string, or change a serial setting.

`serial status`\
`serial send <byte>`\
`serial send_string <text>`\
`serial config get`\
`serial config set <key> <value>`
]

#block(breakable: false)[
#idx("plotter (IPC)")*plotter* #h(4pt) Inspect the plot, export a copy or clear it.

`plotter status`\
`plotter export [path]`\
`plotter clear`
]

== Input, images and recording

#block(breakable: false)[
#idx("input (IPC)")*input* #h(4pt) Tap or hold a key, type text, or send joystick, mouse and light-gun input. A zero bit in an input state row means pressed.

`input keydown|keyup <name>`\
`input key <name> [hold=N]`\
`input chord <M+K> [hold=N]`\
`input type <text>`\
`input joy <0|1> <dir>`\
`input mouse move <dx> <dy>`\
`input mouse button <L|M|R> <down|up>`\
`input mouse buttons <mask>`\
`input gun move <x> <y>`\
`input gun trigger <down|up>`\
`input state [row]`
]

#block(breakable: false)[
#idx("autotype (IPC)")*autotype* #h(4pt) Queue text. A successful reply confirms queuing. Poll status for completion or clear pending input.

`autotype <text>`\
`autotype status`\
`autotype clear`
]

#block(breakable: false)[
#idx("screenshot (IPC)")*screenshot* #h(4pt) Save the machine frame as PNG. The window form needs a graphical window.

`screenshot [path]`\
`screenshot window <path>`
]

#block(breakable: false)[
#idx("repaint (IPC)")*repaint* #h(4pt) Redraw the window, optionally saving an image.

`repaint [--screenshot PATH]`
]

#block(breakable: false)[
#idx("gfx (IPC)")*gfx* #h(4pt) Decode pixels, inspect the palette or paint a pixel in a memory-backed image.

`gfx view <addr> <w> <h> <mode> [path]`\
`gfx decode <hex> <mode>`\
`gfx paint <addr> <w> <h> <mode> <x> <y> <color>`\
`gfx palette`
]

#block(breakable: false)[
#idx("frames (IPC)")*frames* #h(4pt) Advance a fixed number of frames. A filename ending in .gif produces a single animation.

`frames dump <pattern> <count> [delay_cs]`
]

#block(breakable: false)[
#idx("record (IPC)")*record* #h(4pt) Start, inspect or stop WAV audio, YM register logging or AVI video. Stop the recorder to finish the file.

`record wav|ym start <path>`\
`record avi start <path> [quality]`\
`record wav|ym|avi stop|status`
]

#block(breakable: false)[
#idx("session (IPC)")*session* #h(4pt) Record a session with its starting state or replay an existing recording. Check state and frame count with status.

`session record <path>`\
`session play <path>`\
`session stop`\
`session status`
]

== Settings and tools

#block(breakable: false)[
#idx("config (IPC)")*config* #h(4pt) Read a setting or stage a change. Apply rebuilds the machine. Save writes settings to disk. Check config get file first.

`config get <key>`\
`config set <key> <val>`\
`config apply`\
`config save`
]

#block(breakable: false)[
#idx("profile (IPC)")*profile* #h(4pt) List, select, save or delete named configuration profiles.

`profile list|current`\
`profile load|delete <name>`\
`profile save <name> [description]`
]

#block(breakable: false)[
#idx("devtools (IPC)")*devtools* #h(4pt) Open or close the debugger or show a named tool window.

`devtools <on|off|show|hide> [name]`
]

== Common errors

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4pt,
  [*Code*], [*What to check*],
  [400], [Check spelling, argument count, quoting and numeric ranges with `help`.],
  [403], [Use a permitted output folder and check file permissions.],
  [404], [Check the command with `commands` and the file path on the emulator host.],
  [408], [The condition did not occur before the timeout. Inspect the machine state.],
  [409], [Read the reason. A machine still starting and a different breakpoint firing require different actions.],
  [415], [Check that the file is in a supported format.],
  [500], [Inspect the emulator log and check that the destination has space.],
  [502], [A connected window could not read the core’s reply. Check both versions.],
  [503], [Check whether the requested window or machine exists and whether it is shutting down.],
  [504], [The main loop took too long. Check for an open dialog before retrying.],
  [507], [The serial receive queue is full. Let the CPC drain it before sending more.],
)
