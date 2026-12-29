#import "../template.typ": *
#set-chapter("Telnet Console")

= Telnet Console

#intro[
  Use a terminal to send keystrokes to the CPC and read what BASIC or CP/M
  prints. This works even when you start konCePCja with `-H`.
]

== Connecting

#idx("telnet console")Read `ports.telnet` in the startup manifest, or send
#ipc-cmd[telnet status] over IPC to find the console of a running machine.
The console starts looking at port 6544. If that port is in use, the number
can change independently of the IPC port.

If the manifest says `telnet: 6544`, open a terminal on the same computer
and run

```
nc 127.0.0.1 6544
```

Look for the `konCePCja CPC Telnet Console` banner. One client at a time
can use the console. Connecting from a second terminal replaces the first.

== What you see and type

#idx("CP/M")The console mirrors the firmware text output routine
(`TXT OUTPUT`, address `&BB5A`) and CP/M's BDOS function 2. Programs that
draw characters directly into screen memory bypass both. BASIC's line
editor also echoes keystrokes through a different routine, so a command
can run even when you never see the text you typed.

A Telnet client can send its terminal size and supported options as soon
as it connects. The console discards those messages. It queues typed
characters for the CPC keyboard and translates these control sequences.

#table(
  columns: (auto, auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*You type*], [*CPC key*], [*Notes*],
  [Arrow keys (`ESC [ A`…`D`)], [Cursor #fkey[Up]/#fkey[Down]/#fkey[Left]/#fkey[Right]], [Standard ANSI cursor sequences],
  [`ESC` (alone)], [#fkey[ESC]], [Bare escape],
  [`Backspace` / `DEL`], [#fkey[DEL]], [`0x7F` or `0x08`],
  [`Tab`], [#fkey[TAB]], [],
  [`Ctrl+C`], [#fkey[ESC]], [Common telnet interrupt],
  [`Return` / `Enter`], [#fkey[RETURN]], [CR and LF both map to RETURN],
  [Printable ASCII], [the matching key], [Direct pass-through],
)

== Run a BASIC command

Wait for the CPC's `Ready` prompt, type `PRINT 13*7` and press
#fkey[Return]. Look for `91` followed by another `Ready`. This also
works as a check in a script. Searching the received text for the
command itself would miss a successful run.

To try several lines, enter each of these at the BASIC prompt.

```basic
10 FOR I=1 TO 3
20 PRINT "PASS";I
30 NEXT I
RUN
```

The CPC prints three numbered lines. To repeat them, type `RUN` again.
If you see the banner but no result, check that the emulator is running
and BASIC is waiting for input. A paused CPC will only type queued
characters when you resume it.

== Interrupt a program

A received Ctrl+C byte becomes one CPC #fkey[Esc] press. Some terminal
programs intercept Ctrl+C and close the connection. In that case use
the emulator window, or send #ipc-cmd[input key ESC] through IPC.
A running BASIC program may need a second press to break.

== Trace unexpected input

Start konCePCja with `-v` and watch the terminal. The
`Telnet input` line counts bytes left after option negotiation.
`Autotype` reports queued actions, including input from other sources.
Use #ipc-cmd[autotype status] to check whether there is still text waiting.
Typing a character can take several keyboard scans, so leave enough time
for the CPC to print the result before closing a scripted connection.
