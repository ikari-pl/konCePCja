#import "../template.typ": *
#set-chapter("IPC Debugging Interface")

= IPC Debugging Interface

#intro[
  konCePCja exposes a TCP control interface that lets external scripts and tools
  drive and inspect the emulated machine in depth: pause and step the processor,
  read and write memory and every hardware register, set conditional breakpoints
  and watchpoints, search memory, inject input, and hash state for regression
  testing. This chapter is the working reference.
]

#figure(image("../images/topology.svg", width: 92%), caption: [konCePCja exposes three TCP services; this chapter covers IPC (default port 6543)])

== Connecting

#idx("IPC")Start `koncepcja -H` in a terminal. Find the block beginning
`--- # koncepcja` in its output. Under `ports`, copy the number beside
`ipc`. Each running copy can have a different number. Use `binary` for
a second window with `--connect` and `telnet` for BASIC (Chapter 10).

If the IPC port is 6543, open another terminal and run
`nc 127.0.0.1 6543`. Send `ping` and check for `OK pong`. Then send
`version` to confirm which copy answered. The following examples use
6543. Substitute the port of your own instance.

Send one command per line. A reply starts with `OK` or `ERR`. Some
replies continue on further lines. To read a complete reply in a script,
send `disconnect` on the following line and read until the socket closes.
This leaves the machine running. The `quit` command ends the emulator
without a prompt for unsaved discs.

Use decimal or prefix hexadecimal values with `0x`. Quote a path containing
spaces, as in `load "My Games/demo.dsk"`. Commands that type text keep
the quotes. A semicolon separates commands even in typed text, so send
`~SEMICOLON~` for that key. Each command gets its own reply.

== Lifecycle and loading

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`ping`], [Replies `OK pong`],
  [`version`], [Version string],
  [`help`], [List all commands],
  [`pause` / `run`], [Pause or resume emulation],
  [`reset`], [Hard reset the CPC],
  [`quit [code]`], [Exit the emulator (default code 0)],
  [`load <path>`], [Load by extension: `.dsk` (drive A), `.sna`, `.cpr` / `.xpr`, or `.bin` (loaded at #port[0x6000])],
)

== Registers

#idx("registers, IPC")Read or write the Z80 register file, and read the custom
chips' live state:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`regs`], [Dump all Z80 registers (`A`, `F`, … `PC`, plus `IM` and `HALT`)],
  [`reg get <name>`], [One register --- `A`…`L`, `AF`…`SP`, the shadow set `AF'`…`HL'`, `I`, `R`, `IM`, `IFF1`, `IFF2`],
  [`reg set <name> <value>`], [Write a register],
  [`regs crtc`], [CRTC registers `R0`–`R17` and internal counters],
  [`regs ga`], [Gate Array state --- mode, pen, all 17 inks, ROM/RAM config],
  [`regs psg`], [AY-3-8912 registers `R0`–`R15`],
)

== Memory

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`mem read <addr> <len> [ascii]`], [Read memory through Z80 banking],
  [`mem write <addr> <hex>`], [Write a hex byte string],
  [`mem fill <addr> <len> <hex>`], [Fill with a repeating pattern],
  [`mem compare <a1> <a2> <len>`], [Compare two regions; lists up to 64 differences],
)

#idx("memory banking")By default reads see the standard Z80 view, with ROM
overlaid at #port[0x0000]. Use `--view=ram` to see the
underlying RAM. Use `--bank=N` to read a physical 16 KB bank even when it
is paged out. For example, on a 6128, pause and compare these two reads.

```
mem read 0x4123 1 --bank=1
mem read 0x4123 1 --bank=5
```

Both read offset `0x0123` within the selected page. In the standard RAM
configuration the CPU sees page 1 there. Configuration 5 maps page 5
there instead (Chapter 5). Neither read changes the mapping.

== Breakpoints

#idx("breakpoints, IPC")Execution breakpoints can be plain, conditional, or
counted:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`bp add <addr> [if <expr>] [pass <N>]`], [Add a breakpoint, optionally conditional and/or skipping its first #emph[N]−1 hits],
  [`bp del <addr>` / `bp clear`], [Remove one or all],
  [`bp list`], [List breakpoints with their conditions and hit counts],
)

```bash
# Break at the interrupt handler only when A exceeds 0x10
echo "bp add 0x0038 if A > #10" | nc -w 1 localhost 6543

# Break at 0x4000 on its 100th execution
echo "bp add 0x4000 pass 100" | nc -w 1 localhost 6543
```

== Watchpoints

#idx("watchpoints")Watchpoints break on memory #emph[access] rather than
execution:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`wp add <addr> [len] [r|w|rw] [if <expr>]`], [Watch a range for read, write, or both (default: 1 byte, `rw`)],
  [`wp del <index>` / `wp clear`], [Remove one or all],
  [`wp list`], [List watchpoints],
)

A watchpoint condition can use the special variables `address`, `value`, and
`previous` to inspect the access that triggered it:

```bash
# Break only when a value above 0x80 is written to screen memory
echo "wp add 0xC000 256 w if value > #80" | nc -w 1 localhost 6543
```

== I/O breakpoints

#idx("I/O breakpoints")Break on Z80 `IN`/`OUT` to a port. Because the CPC
decodes I/O addresses incompletely, ports are matched through a mask; the `X`
shorthand wildcards a nibble:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Shorthand*], [*Matches*],
  [`7FXX`], [Gate Array: pen, colour, screen mode, banking (#port[0x7F00], mask #port[0xFF00])],
  [`BCXX`], [CRTC register select],
  [`FBXX`], [FDC data register],
  [`F5XX`], [PPI port B (VSYNC, tape input, printer busy)],
  [`EFXX`], [Printer port],
)

```bash
echo "iobp add 7FXX out" | nc -w 1 localhost 6543   # any Gate Array OUT
```

== Expression syntax

#idx("expression syntax")Conditional breakpoints, watchpoints, and I/O
breakpoints share a WinAPE-inspired expression language. All arithmetic is 32-bit
signed; comparisons return −1 for true and 0 for false.

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Category*], [*Tokens*],
  [Operators (low→high)], [`or`, `xor`, `and`, comparisons (`< <= = >= > <>`), `+ -`, `* / mod`, unary `not`],
  [Numbers], [decimal `42`, hex `#FF`/`&FF`/`0xFF`, binary `%10110`/`0b10110`],
  [Registers], [`A`…`L`, `AF`…`SP`, `IXh`/`IXl`, shadows `AF'`…`HL'`],
  [Context], [`address`, `value`, `previous`, `mode`],
  [Functions], [`peek(addr)`, `byte/hibyte/word/hiword(v)`, `ay(reg)`, `crtc(reg)`, `timer_start/stop(id)`],
)

```
A > #10 and B <> 0
peek(HL) = #C9
PC >= #8000 and PC < #C000
```

== Stepping and waiting

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`step [N]`], [Single-step N instructions],
  [`step over [N]`], [Step, skipping over `CALL`/`RST`],
  [`step out`], [Run until the current routine returns],
  [`step to <addr>`], [Run until PC reaches an address],
  [`step frame [N]`], [Advance N complete video frames],
  [`wait pc <addr> [ms]`], [Resume, block until PC reaches addr, then pause],
  [`wait mem <addr> <val> [mask] [ms]`], [Block until memory matches],
  [`wait bp [ms]`], [Block until any breakpoint fires],
  [`wait vbl <count> [ms]`], [Wait N vertical blanks (~20 ms each at speed 4)],
)

`wait pc`, `wait mem` and `wait vbl` resume emulation and pause again
when done. `wait bp` leaves the run state alone. Send `run` first if
the machine is paused and you want to catch the next hit.

The default timeout is 5000 ms. For `wait vbl`, add 20 ms per frame,
so `wait vbl 150` allows 8000 ms. Below speed 4 a frame takes longer, and
the allowance is 80 ms divided by the speed: 40 ms per frame at speed 2. An explicit timeout replaces the
whole allowance. Expiry returns `ERR 408 timeout`.

== Inspecting code and memory

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`disasm <addr> <count> [--symbols]`], [Disassemble N instructions],
  [`disasm follow <addr>`], [Recursive disassembly following jumps and calls],
  [`disasm refs <addr>`], [Find all instructions targeting an address],
  [`stack [depth]`], [Walk the call stack from `SP`, marking likely return addresses `[call]`],
  [`mem find hex <start> <end> <pat>`], [Search bytes (`??` = wildcard)],
  [`mem find text <start> <end> <str>`], [Search ASCII text],
  [`mem find asm <start> <end> <pat>`], [Search instructions (`*` = operand wildcard)],
  [`sym load/add/del/list/lookup`], [Manage and query the symbol table],
)

== Injecting input

#idx("input injection")Keyboard, joystick, and mouse input are all driveable
(keys take a friendly name or a single character):

```
input keydown SHIFT
input key RETURN
input keyup SHIFT
input type mode 1~RETURN~
input joy 0 F1
input joy 0 0
input mouse move 10 -4
```

Use `input chord SHIFT+RETURN` to tap both keys together. Release a
held key with `keyup` and clear all joystick buttons with `input joy 0 0`.
Mouse motion is relative and requires an emulated mouse.

#note[
  `input type` and `autotype` share one typing path: both understand WinAPE
  `~KEY~` tokens (`~RETURN~`, `~PAUSE n~`, ...) and newlines, and both return
  `OK` immediately while the text drains over the next keyboard scans
  (`autotype status` reports progress). Because the IPC parser splits a line
  on `;` to chain commands, a literal semicolon cannot appear in typed text ---
  use `~SEMICOLON~` instead.
]

== Hashes for regression testing

#idx("hashes")For continuous integration, CRC32 hashes turn machine state into a
single comparable value:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Command*], [*Description*],
  [`hash frame`], [CRC32 of the 768 × 272 RGB frame before scaling, with frame number and dimensions],
  [`hash vram`], [Same frame CRC32 alone],
  [`hash mem <addr> <len>`], [CRC32 of a memory range],
  [`hash regs`], [CRC32 of the packed register state],
)

== Run BASIC and check the result

#idx("scripted testing")Start a fresh headless 6128 before trying this
example. The script resets it and writes to RAM at `&6000`. It waits for
BASIC to write a marker there. The readback distinguishes a command that
entered the queue from one the CPC actually executed.

Save this as `check.py` and run `python3 check.py 6543`, substituting your
IPC port. The script leaves the emulator paused so you can inspect it.

```python
import socket
import sys

def ask(command):
    with socket.create_connection(
        ("127.0.0.1", int(sys.argv[1])), timeout=15
    ) as sock:
        sock.sendall((command + "\ndisconnect\n").encode())
        reply = sock.makefile("rb").read().decode().strip()
    if not reply.startswith("OK"):
        raise RuntimeError(command + " -> " + reply)
    return reply

ask("reset")
ask("wait vbl 150 10000")
ask("mem write 0x6000 00")
ask("autotype POKE &6000,91~RETURN~")
ask("wait mem 0x6000 91 255 10000")
print(ask("mem read 0x6000 1 --view=ram"))
```

The last byte should be `5B`, hexadecimal for 91. The mask 255 compares all
eight bits. The two waits have a 10,000 millisecond limit. A timeout is a
reason to inspect the screen with `screenshot` and the input queue with
`autotype status`. Send `run` to resume.

== Diagnosing a stop

A successful `ping` tells you the server is listening. Machine commands
can still wait up to ten seconds during startup. If the reply is
`ERR 409 machine-not-ready`, check the startup log for missing ROMs.
Window queries can wait up to three seconds for a GUI launch. In a
headless run, `config get window` returns `ERR 503 no-window` immediately.

Use `wait pc 0x6000 5000` when you know the target. Reaching it succeeds
even if a breakpoint already exists there. If a different breakpoint wins,
`ERR 409 stopped-elsewhere` tells you why. Read `regs`, `bp list` and
`wp list` before resuming. Use `wait bp 5000` to wait for any armed
breakpoint on a running machine.
