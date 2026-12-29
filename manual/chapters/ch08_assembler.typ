#import "../template.typ": *
#set-chapter("Z80 Assembler")

= Z80 Assembler

#intro[
  konCePCja includes an integrated Z80 assembler, so you can write machine code
  and assemble it straight into the emulated machine's memory without leaving the
  emulator --- ideal for patching a game, trying an idea, or learning Z80 by
  watching code run.
]

== Using the assembler

#idx("assembler")Open the assembler window from the developer-tools toolbar
(#fkey[F12]). Type or paste Z80 source into the editor and assemble it; the
resulting bytes are written directly into CPC memory at the addresses your source
specifies. Assembly happens in two passes --- the first builds the symbol table
and measures each instruction, the second emits the bytes --- so labels can be
referenced before they are defined. Errors are reported with line numbers, and
nothing is written to memory while there are any. A word alone on a line is a
label; when nothing refers to it you get a warning, because a mistyped `exz`
looks the same. The symbol table from a successful assembly is available for inspection and for
the disassembler.

#figure(image("../images/devtools-assembler.png", width: 80%), caption: [The assembler window with a short example assembled to #port[\&4000]: source on the left with syntax highlighting, and the toolbar to assemble, check, format, load, and save])

== Syntax

The assembler accepts standard Z80 mnemonics, labels, directives, and an
expression evaluator.

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*Element*], [*Form*],
  [Label], [`name:` (or `name`, or `.name`) at the start of a line; referenced by name],
  [Origin], [`org <addr>` sets the assembly address],
  [Define bytes], [`db` / `defb` --- byte values and strings, separated by commas; `defm` and `text` mean the same],
  [Define words], [`dw` / `defw` --- 16-bit values],
  [Define space], [`ds` / `defs <n>` --- reserve n bytes],
  [Constant], [`name equ <value>`, or `name defl <value>` for one that can change from line to line],
  [Character], [`'A'` or `"A"` anywhere a number fits],
  [Comment], [`;` to end of line],
)

#idx("number prefixes")In expressions, #cmd[\&] (or #cmd[\#]) introduces a
hexadecimal number and #cmd[%] a binary one; the usual arithmetic and bitwise
operators are available, `and`, `or`, `xor` and `mod` also as words. Operators
apply from left to right. A value has to fit its operand: `ld a,300` and
`ld a,(ix+200)` are errors.

```
        org   &4000
screen  equ   &C000

start:  ld    hl, screen      ; top-left of the screen
        ld    bc, &4000       ; 16K to fill
loop:   ld    (hl), %10101010 ; a striped byte
        inc   hl
        dec   bc
        ld    a, b
        or    c
        jr    nz, loop
        ret
```

#note[
  The first release of the assembler covers the full instruction set, labels,
  the directives above, and expressions. Macros, conditional assembly, repeat
  blocks, and file includes are not yet supported.
]

== Driving the assembler over IPC

#idx("asm IPC")The assembler is also scriptable through the IPC interface
(Chapter 9), so a build script can assemble code into the machine and read back
the results:

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*Command*], [*Description*],
  [`asm text <source>`], [Set the source buffer],
  [`asm load <file>`], [Load source from a file],
  [`asm assemble`], [Assemble into memory],
  [`asm errors`], [Read back any assembly errors and warnings],
  [`asm symbols`], [Read the resulting symbol table],
  [`asm source`], [Read the current source buffer],
)

== Catch a write from a BASIC call

#idx("watchpoint example")Start a fresh 6128 with no watchpoints and
wait for BASIC. This example uses six bytes starting at `&8000` and
writes one byte to `&6000`. Save this text as `marker.asm`.

```
        org &8000
        ld a, &5B
        ld (&6000), a
        ret
```

Send these commands over IPC. Use the full path to the source file,
in double quotes if it contains spaces.

```
pause
asm load marker.asm
asm errors
asm assemble
mem read 0x8000 6
```

Look for `OK no-errors`, then `OK bytes=6 start=8000 end=8006`.
The end address is the first byte *after* the code. The read should
return `OK 3E5B320060C9`. If you edit the file, repeat `asm load`
before checking again.

Now set the destination byte to zero and watch for a write. The
`autotype` command queues a BASIC call. The CPC reads it when you
send `run`.

```
mem write 0x6000 00
wp add 0x6000 1 w
autotype CALL &8000~RETURN~
run
wait bp 5000
disasm 0x8000 3
```

Check the address and the old and new values in the stop report.

```
OK PC=8005 WATCH=1 WP_ADDR=6000 WP_VAL=5B WP_OLD=00
```

The store begins at `8002` and occupies three bytes. The next
instruction at `8005` is `ret`. The store has already happened, so
`mem read 0x6000 1` now returns `OK 5B`.

Finish the call and let BASIC print the same byte in decimal. Check
`wp list` first and replace 0 below if the watchpoint has another index.

```
wp del 0
autotype PRINT PEEK(&6000)~RETURN~
wait vbl 150
```

#figure(image("../images/marker-result.png", width: 68%), caption: [BASIC reads 91, the decimal value of the byte the Z80 wrote.])

The machine is paused again. Use `screenshot` to capture the result
even in headless mode, then `run` to continue.
