# konCePCja IPC Protocol Reference

TCP text protocol on **localhost:6543**. One command per line, newline-terminated.
Responses start with `OK` or `ERR <code> <reason>`. A line may chain multiple
commands separated by `;` — each runs in order and gets its own response.

Connect with `nc`: `echo "ping" | nc -w 1 localhost 6543`

Some replies end with a bracket such as `[PC=8000 SP=BFF8|paused|...]`.
While the CPC runs, the registers and banking in this bracket describe
the last completed frame (initially the board at startup). A running reply
does not wait for another frame. At a settled stop, the bracket reflects
edits and steps made since the last frame. An event sees the machine at
the event.

### Arguments

Words are separated by blanks. A path (or any other word) with a blank or a
`;` in it goes in double quotes: `load "My Games/a.dsk"`. A quote opens such a
word only at its beginning, and only when a closing one ends it; anywhere else
it is a character, so `autotype run"game` types what it says. A command that
gets more words than it takes refuses (`ERR 400 too-many-words`), so a path
whose quotes were forgotten is not cut at the blank. The commands that take
text (`autotype`, `input type`, `asm text`, ...) use the rest of the command as
it is. A `;` still ends the command: `asm text ld a,1 ; note` runs `note` as a
command of its own. Double quotes do not protect a `;` in `autotype`,
`input type` and `remote type`, where a quote is a character to type.
`config set m4_sd_path` also takes the rest of the command, except that a path in double quotes is
stored without them.

A path of a host file may be absolute or relative to the emulator's working
folder. One that leads out of that folder through `..` is
`ERR 403 path-traversal-blocked`. Two commands take less, with the same reply:
`plotter export` only a relative path without `..`, and `remote dbg sym` no
path with a `..` folder in it (see their rows).

A number is hex after `$`, `&`, `#` or `0x`, else decimal, else bare hex
(`C004`); one with anything else in it (`$BB5Q`) is `ERR 400 bad-number`. Data
bytes are two hex digits each, run together or apart, with or without a
prefix on each word (`C30040`, `C3 00 40`, `0xC3`); a digit missing or
mistyped is `ERR 400 bad-hex`, and nothing is written.

A connection stays open for as many lines as the client sends, until it sends
`disconnect`, closes, or is silent for 60 s. A last command without a newline
runs when the client closes its side. A line longer than 4 MiB is refused
once with `ERR 400 line-too-long`, and the rest of it, up to its newline, is
dropped rather than run as a command. Paths are UTF-8; on Windows a path that
is not gets an error reply (`ERR 400 bad-path` from most commands). Up to 32
connections are served at once; more wait until one closes. Commands still run
one at a time, whoever sent them: the server takes one line from each client in
turn, so the commands of one line are never mixed with another client's, and a
command that waits (`wait`, `input key`, `step frame`) holds every client up
until it ends. A client that leaves a reply unread for 10 s is dropped.

The port is not an HTTP server, and a web page must not be able to drive the
emulator through the browser. A line that is an HTTP request line (`GET /...`,
`POST /...`, or any `<method> <target> HTTP/...`), that starts with `Host:` or
`Origin:`, or that holds a NUL byte is answered with
`ERR 400 http-not-supported` and the connection is closed; neither that line
nor anything after it is run.

The server starts listening before the configuration is loaded and the machine
built. `ping`, `version`, `help` and `commands` answer at once. Every other
command (`quit` too) waits until the start is over, normally well under a
second, and then runs; one that has waited 10 s is refused with
`ERR 409 machine-not-ready` and is not run. A machine that failed to rebuild
later on (`config apply`) refuses `reset` (after 1 s) and `gfx view|paint` with
the same error, reads as open bus (`FF`), drops memory writes and refuses
`load` of a `.bin` with `ERR 500 load-bin`. `mem read` caps
`len` at 4 MiB and `mem fill`/`mem compare` at 64K (`ERR 400 len …`), since
addresses wrap at 64K and an unbounded len only meant an unbounded reply
blocking the single-threaded server.

On a local GUI launch, `config get window`, `config get fullscreen` and
`config set fullscreen 0|1` wait up to 3 seconds for the main window.
They return `ERR 503 no-window` if that time expires or video setup falls
back to headless. With `--headless` they return that error immediately.

A second, binary protocol for out-of-process frontends (several clients,
pushed events, bulk memory) is specified in
[protocol/kcpc-binary-v1.md](protocol/kcpc-binary-v1.md), and implemented
in full. Its server listens on its own port (6545 by default, `ports.binary`
in the manifest below; `[ipc] binary_port_enabled=0` turns it off). It pushes
run-state, breakpoint, symbol, media and machine changes to its clients
whoever caused them, a `pause`, `step`, `bp add` or `load` sent here
included, and it reads and changes the machine through the same tables and
loaders as this protocol: `config` keys, the breakpoint lists, the symbol
table, `load`. It does not replace this protocol. Its layouts may change
until the remote GUI has shipped (major version 0): a client must be built
from the same checkout as the core.

The port is only the default: every server tries the next ones when its port is
taken (this one 6543 to 6552), so a stale instance can hold 6543 and the new
one lands elsewhere. With the whole range taken the system picks a port. Read
the real ports from the **startup manifest**, one YAML document the emulator
prints on stdout once its servers are up:

```yaml
--- # koncepcja
manifest_version: 4        # 4 added connect; 3 ports.binary; 2 split run_tier / effective_tier
version: 'v6.3.1'
build: 'dba77141'
pid: 4242
mode: headless            # or gui
connect: null             # a `--connect` frontend: the core's KCPC port it shows
ports:
  ipc: 6545
  telnet: 6546
  binary: 6547            # the KCPC binary server; null with [ipc] binary_port_enabled=0
  m4_http: null           # null = that server is not running
m4_bind_ip: null
machine:
  model: 2                # 0=464, 1=664, 2=6128, 3=6128+
  ram_size_kb: 128
  run_tier: 'auto'        # the [system] run_tier POLICY, as `tier` reports policy=
  effective_tier: 'fast'  # the tier the machine resolved to, as `tier` reports effective=
config_file: '/home/u/.config/koncepcja/koncepcja.cfg'
...
```

Slice it out of the log between `--- # koncepcja` and `...`. Version 4 added `connect`: a GUI started with `--connect <port>` builds no machine, so its manifest has `connect: <port>`, `machine: null`, its own `ports.ipc` and no other server (see *--connect frontends* below). Version 3 added `ports.binary`. Version 2 split the tier into `run_tier` (policy) and `effective_tier`; a version-1 manifest carried the effective tier under `run_tier`.

Commands that change machine state — `reset`, `load` of a snapshot or a
`.bin`, `snapshot save|load`, the `disk` family, `profile load`,
`config apply`, `session record|play|stop`, `step`, and the `rom` family
(`list`|`load`|`unload`|`info`, which read or change the live ROM table) —
first pause the CPC and wait for
the Z80 thread to leave the frame it is in. That wait is bounded (5 s; `step`
uses its own 1 s). If the thread is stuck, the command answers
`ERR 409 z80-not-idle`, changes nothing, and leaves the machine running or
paused exactly as it found it. After one such timeout, later commands give up
after 250 ms until the thread is seen idle again.

## Companion: Telnet Console (port 6544)

A separate persistent TCP connection on **port 6544** provides a text terminal
for the CPC — everything the CPC prints appears in the terminal, and everything
typed is injected as keyboard input. Unlike IPC (one-shot command/response),
the telnet console keeps the connection open.

```bash
nc localhost 6544       # connect — type to interact with the CPC
```

- Output is captured by hooking TXT_OUTPUT (&BB5A) for AMSDOS and BDOS C_WRITE (PC=0x0005, C=2) for CP/M
- Input is fed through AutoTypeQueue with ANSI escape → CPC key mapping
- Single client at a time; a new connection replaces the existing one as soon
  as it sends something, or after 300 ms of silence
- When 6544 is taken it tries the next ports up to 6553, then lets the system
  pick one
- A connection that opens with an HTTP request (a web browser) is closed:
  nothing from it is typed, and a client that was connected stays
- `telnet status` on the IPC port reports the actual port and whether a client
  is connected

See CLAUDE.md § Telnet Console for architecture details and key mappings.

> **The console mirrors firmware OUTPUT only.** The line editor's echo of
> characters you inject never routes through TXT_OUTPUT, so nothing sent with
> `autotype` / `input type` appears on this stream. Assert on what the program
> *prints* (`Ready`, a catalogue footer, `PRINT` output) — never on the text you
> typed. Searching the mirror for your own keystrokes always fails, no matter
> how well typing works, and has repeatedly been mistaken for a keyboard bug.
> To confirm input landed, read the screen back (`screenshot`) instead.

## --connect frontends

`koncepcja --connect <port>` starts the GUI as the frontend of a core that
is already running (`koncepcja -H`, or a UI-free build): `<port>` is the
core's `ports.binary`. It builds no machine. It connects over the KCPC
binary protocol, asks for control without forcing it, shows the core's
frames from its shared-memory frame ring, and mirrors its run state. When
the core goes away the window stays, says it is disconnected and tries the
same port again. Frames are shown by a thread of their own, woken by
`EVT_FRAME` (and every 100 ms, for a frame no event announced): a request
the core is slow to answer (a step, a refresh, `pause`, `remote take`, a
key) never holds up the picture (beads-o24c). It shows every frame, or every
second one while the core runs unpaced or showing falls behind (`interval=2`
in `remote`).

Input (beads-3sp.4): the window's keys go through the frontend's own keymap
and reach the core as KCPC `KEY` lines (SHIFT and CONTROL as keys of their
own, as the local path drives them); joysticks (gamepads, the keyboard's
joystick emulation, joystick-presses-keys mode, the virtual joystick) as
`KEY` lines in rows 9 and 6; paste and the virtual keyboard as `TEXT`, which
the core's typing queue types in step with its keyboard scans. Host chords
(Cmd/Ctrl+K/O/S) and emulator-command keys (F1, F2, ...) stay in the
frontend. A press sends its SHIFT and CONTROL lines before the key line, a
release the key line first, so the core never scans a key without its
modifiers. A line already as asked (a gamepad stick held past its threshold
repeats its press) is not sent again. The frontend knows only the lines it
pressed: a line it holds that the core's own text IPC or typing queue lets go
of is not noticed, and stays up on the core until the key is released and
pressed again in the window. A release is sent at once, never held
back as the local keyboard manager may: a key held for less than a CPC frame
may go unseen, as on the real keyboard. When the window loses focus the
frontend lets go of the keys it holds, and only those (one `KEY` up per
line; nothing when it holds none): a key another client, the core's text
IPC or its typing queue holds stays down, and the core is not paused. As an observer it
sends nothing and says why. Input waits in a bounded queue for the session
thread, the lines of one key all or none: what does not fit, or comes while
the link is down, is dropped. A release dropped from a full queue, or one the
core did not answer, is made good with one `KEYS_RELEASE`; nothing is owed
when the link went down, since the core lets go of a lost controller's keys.
One paste sends at most 64 KiB of text; a chunk of it the core refuses or
does not answer ends that paste, and the window says so. The mouse and the
light gun are not sent yet.

The frontend runs a text IPC of its own (its manifest's `ports.ipc`), which
answers only this:

| Command | Reply |
|---------|-------|
| `ping`, `version`, `gui`, `quit [code]` | As on a core |
| `pause`, `run` | Sent to the core as KCPC `PAUSE`/`RUN`. `OK <status>`, or `ERR 409 not-controller`, `ERR 503 not-connected`, `ERR 504 timeout` |
| `remote` | `OK link=connected\|connecting\|disconnected port= client= controller= role=controller\|observer paused= ring= shown= pump= seq= interval= failures= pid= input_sent= input_dropped= [command_error="..."] [why=...]`. `command_error` reports a refused or failed command until a command succeeds or the link closes. It uses the same quoting as `remote dbg state`. The trailing `why` explains a lost link or missing picture independently. `shown` counts frames shown, `pump` the frame pump's looks at the ring (each event, and every 100 ms without one): it keeps moving while the core is paused, so a `pump` that stands still means the frontend's frame pump is stuck. Without a ring the session asks FB_INFO again about once a second. `input_sent` counts input requests the core took, `input_dropped` input not sent, and `last_drop=none\|observer\|not-connected\|queue-full\|refused\|timeout\|skipped-text` says why the last was not (`skipped-text`: keys a paste or the virtual keyboard asked for that `TEXT` cannot carry) |
| `remote take` | Takes control by force (KCPC `CONTROL`) |
| `remote fullscreen [on\|off\|toggle]` | The window to fullscreen, back, or the other way (default); answers `OK fullscreen=0\|1` once the main loop applied it. The last frame is drawn again, connected or not |
| `remote key <name>` | Presses and releases a host key (SDL key name, e.g. `F1`) in the window, through its own keymap and actions, as if typed. A test window (`KONCPC_TEST_WINDOW`) drops it like any host key |
| `remote keydown <name> [shift\|ctrl\|alt\|gui]...`, `remote keyup <name> [...]` | One host key event in the window, down or up, with modifiers: the same path as `remote key`, so a script can hold a key on the core. `keyup` lets go of the CPC key that `keydown` pressed, whatever modifiers it names. `OK` means the event was handed to the window's event loop; what reached the core is read from `remote` (`input_sent`, `input_dropped`, `last_drop`). `ERR 409 not-controller` as an observer, `ERR 503 not-connected` without a link, `ERR 400 unknown-key`/`unknown-modifier` |
| `remote type <text>` | Types the rest of the line, spaces included, as paste and the virtual keyboard do (KCPC `TEXT`); `\n` is RETURN. A `~` is left out, as the CPC cannot type it, so `~KEY~` tokens cannot be sent this way. `OK` once queued, `OK truncated=<bytes>` when the text passed 64 KiB and only that much was queued; `ERR 409 not-controller`, `ERR 503 not-connected`, `ERR 503 busy` (the input queue is full) |
| `remote joy <0\|1> <up\|down\|left\|right\|fire1\|fire2> <down\|up>` | A joystick control, as a gamepad presses it (joystick-presses-keys mode applies). Answers as `remote keydown` |
| `remote focus lost` | The window loses the keyboard focus: the frontend lets go of the keys it holds (`KEY` ups), and only those. Answers as `remote keydown` |
| `remote wait connected\|disconnected [ms]` | Waits for the link; `ERR 504 timeout <status>` |
| `devtools [on\|off\|show\|hide] [name]` | As on a core. `show` of a window whose data is not on the wire (all but `registers`, `disassembly`, `memory_hex`, `stack`, `breakpoints`, `symbols`) is `ERR 409 not-on-the-wire` |
| `remote dbg state` | `OK generation= regs=0\|1 step=0\|1 refreshes= breakpoint_stops= failures= age_ms= refresh_ms= requests= control=0\|1 list_reads= bp_generation= sym_generation= bp_list= sym_list= [last_error="..."] [list_error="..."] [why="..."]`: the DevTools cache. The free-text fields come last, in double quotes (a `"` or `\` in them escaped with a `\`, a line break written `\n` or `\r`, so the reply is one line). To parse: the `key=value` pairs up to the first `last_error=`, `list_error=` or `why=` hold no blanks and split on blanks; each of those three is a quoted string, read up to its closing unescaped `"`. `age_ms` since the last refresh landed (-1: none), `refresh_ms`/`requests` of the last refresh, `failures` in a row and the last one's reason, `why` this frontend may not step or edit; `list_reads` the copies of the core's breakpoint lists and symbol table read so far, `bp_generation`/`sym_generation` the core's generation of the newest copy of each; `bp_list`/`sym_list` the state of each copy, `ok`, `unread` (not read yet), `failed` (the last read failed: `list_error` says why) or `offline` |
| `remote dbg wanted` | `OK count=N <view>:<anchor><offset>+<len>=<0\|1> ...`: the ranges the open windows asked for last frame (`cpu`/`ram`; `abs`, `pc`, `sp`) and whether the newest refresh holds each |
| `remote dbg live on\|off` | As if every open window had its Live box ticked (for measuring) |
| `remote dbg regs` | A refresh of the cache the Registers window draws, as the core's `regs` prints it |
| `remote dbg reg set <R> <V>` | The Registers window's edit (`AF BC DE HL IX IY SP PC AF' BC' DE' HL' I R`; Set PC here is `reg set PC <addr>`), waited for. `ERR 400 bad-reg`, `ERR 400 bad-args` (value over 16 bits, 8 for I and R), `ERR 409 <why>` (refused by the core) |
| `remote dbg mem <addr> <len> [ram]` | A refresh of those bytes (CPU view, or the RAM under the ROMs), as the core's `mem read` prints them. `addr` ≤ &FFFF, 1 ≤ `len` ≤ 65536, else `ERR 400 bad-range` |
| `remote dbg disasm <addr> <count> [labels]` | `OK aaaa mnemonic\|aaaa mnemonic...`, disassembled from the cache as the Disassembly window does; 1 ≤ `count` ≤ 256, else `ERR 400 bad-range`. With `labels`, a line the Disassembly window puts a symbol above reads `aaaa name: mnemonic`, from a fresh copy of the core's symbol table |
| `remote dbg step [in\|over\|out]`, `remote dbg step to <addr>` | The step buttons' and Run to here's call, then waits for the step's `EVT_STOPPED`: `OK`, `ERR 409 busy` (a step under way), `ERR 409 <how it ended>` (refused, timed out, `another client controls the core`), `ERR 400 bad-args` (`to` without an address), `ERR 400 usage` (another mode) |
| `remote dbg poke <addr> <byte>` | The Memory Hex byte edit (KCPC `MEM_WRITE`, space `CPU_RAM`), waited for: `OK`, `ERR 400 bad-args`, `ERR 409 <why>` |
| `remote dbg bp list` | A fresh copy of the core's lists (KCPC `BP_LIST`), the one the Breakpoints window draws: `OK count=N generation=G edit=0\|1 <entry>\|<entry>...`, each entry `bp aaaa`, `wp aaaa len=N r\|w\|rw` or `io pppp mask=mmmm r\|w\|rw` (r: in, w: out), then `hits=H pass=P` and ` if <condition>` when it has one. `edit=0`: this frontend may not edit them (`remote dbg state` says why) |
| `remote dbg bp add <addr> [if <expr>] [pass <N>]` | The Breakpoints window's Add BP (KCPC `BP_ADD`, an execution breakpoint), in the core's `bp add` grammar: `if` and `pass` in either order, in any case, the expression running to `pass` or the end; the core parses it. Always sent; the core replaces an entry of that name. Waited for: `OK` (the frontend's current copy showed none there), `OK replaced=1` (it showed one: that one was replaced), `OK may-have-replaced=1` (the copy is not current, so it cannot say: never read, a re-read owed, or an edit of the frontend's own on its way), `ERR 400 usage`, `ERR 400 bad-args`, `ERR 409 <why>` (`another client controls the core`, the core's message for a condition it cannot parse, `the core's probe has no comparator left ...` for `LIMIT_REACHED`), `ERR 504 timeout ... (the edit may still be applied)` |
| `remote dbg wp add <addr> [len] [r\|w\|rw] [if <expr>] [pass <N>]`, `remote dbg iobp add <port> [mask] [in\|out\|both] [if <expr>]` | Add WP and Add IOBP, in the core's `wp add` / `iobp add` grammar (length 1 and `rw`, mask `&FFFF` and `both` when left out; a port such as `BCXX` is port `&BC00` mask `&FF00`). Answers as `bp add` |
| `remote dbg bp del <addr>`, `remote dbg wp del <addr>`, `remote dbg iobp del <port> [mask]` | A row's X (KCPC `BP_DEL`). Unlike the core's `wp del` / `iobp del`, which take a list index, these name the entry by address (an I/O one by port and mask, `&FFFF` when left out, or a `BCXX` port): all KCPC names one by, so every entry of that name goes. So `wp del 0` deletes the watchpoints at &0000, where the core's deletes its first watchpoint. Waited for: `OK`, `ERR 409 <why>` (`no such breakpoint`: nothing of that name, and nothing changed) |
| `remote dbg bp clear [all]`, `remote dbg wp clear`, `remote dbg iobp clear` | The Clear buttons (KCPC `BP_CLEAR`): one list, as the core's `bp clear` etc.; `bp clear all` the three. Any other word after `clear` is `ERR 400 usage` |
| `remote dbg sym list [filter]` | A fresh copy of the core's symbol table (KCPC `SYM_LIST`), the one the Symbols window draws and the Disassembly, Stack and Breakpoints windows label with: `OK count=N generation=G edit=0\|1 aaaa name\|aaaa name...`, the names that contain `filter` |
| `remote dbg sym lookup <addr\|name>` | From a fresh copy, as the core's `sym lookup`: an address first (the core's number syntax, bare hex included), then a name. `OK name` / `OK aaaa`, `ERR 404 no-symbol` |
| `remote dbg sym add <addr> <name>`, `remote dbg sym del <name>` | The Symbols window's Add and a row's X (KCPC `SYM_ADD`, `SYM_DEL`), waited for: `OK`, `ERR 400 bad-args`, `ERR 409 <why>` |
| `remote dbg sym load <path>` | The Symbols window's Load .sym (KCPC `SYM_LOAD`): the core reads the file, by the path made absolute against the frontend's working directory (a loopback core is on the same machine). A path with a `..` in it is `ERR 403 path-traversal-blocked`, checked before anything else, as the window and the core's `sym load` do. `OK`, `ERR 409 <why>` |
| `remote dbg sym save <name>` | The Symbols window's table (a fresh copy of the core's), written to `<name>` under the dump directory (`[file] sdump_dir` when it can be written (it is created when missing), else SDL's preference directory for konCePCja: where user exports go). `<name>` is relative to it: an absolute path, or one with a `..` in it, is `ERR 403 path-traversal-blocked`, and nothing is written outside it; a file there is overwritten. `OK saved=N path=<the full path written>`, `ERR 409 cannot write <path>`, `ERR 409 cannot write: no dump directory can be written` when neither folder can be written. (The window's own Save .sym writes the path typed into it.) |

Every `remote dbg` command that waits for the core gives up after 8 s with
`ERR 504 timeout`; for an edit that means it may still be applied (it was
sent or queued, and the core has not answered). The edits (`bp|wp|iobp
add|del|clear`, `sym ...`) do not read the list first: they have the whole
8 s. A command that needs a copy of a list answers `ERR 503
list-read-failed <why>` at once when the read failed, and `ERR 503
not-connected` without a link. Text from the core in a reply (a refusal, a
read's error, a breakpoint's condition, a symbol's name, a label) has its
line breaks turned into blanks: a reply is always one line. Every `remote dbg` number is read as the core's text IPC
reads one: `$`, `&` or `#` before hex digits; else `0x` hex, a leading `0`
octal when every digit is octal (`010` is 8), or decimal; else bare hex
(`C004`, `beef`, and `018` is &18, `09` is 9). There is no
`remote dbg wp list` or `iobp list`: `remote dbg bp list` lists the three.
Where the core's grammar ignores a word, these commands refuse it
(`ERR 400 bad-args`): an extra word after `bp add <addr>`, a `pass` with no
number after it outside an expression, a pass count above 2147483647, a mask
or length out of range. A condition never holds a `|` (the expression
grammar has none, and the core refuses a condition it cannot parse), so
`bp list` can join entries with one.
| `hash frame` | Reads the core's ring again, shows that frame, and hashes it: `OK crc32= seq= paused= width=768 height=272 stride=2304 format=rgb24`, the same CRC32 the core's own `hash frame` gives for that frame |
| `screenshot <path>` | That frame as a 768x544 PNG, every row twice, as the core's `screenshot` writes it |
| `screenshot` / `screenshot window <path>` | The shown frame to the screenshot directory / the picture the video style keeps, before the window scales it and without the UI. `ERR 503 no-frame` before the first frame, `ERR 500 write-failed` when the file cannot be written |
| `help` | This list |

Everything else is refused with `ERR 409 no-local-machine`: it would act on
a machine, and the frontend has none. Ask the core.

### DevTools in a frontend

F12, Tools ▸ DevTools and `devtools` open the frontend's DevTools against the
core (beads-3sp.6). Registers, Disassembly, Memory Hex, Stack, Breakpoints,
Symbols and the step group (toolbar, Disassembly menu bar, F5/F7) read and
change the core over KCPC; the other windows are greyed out in the menus
until their data is on the wire (beads-3sp.8, beads-3sp.9). The windows draw
from a cache the frontend's session thread refreshes, so a window never waits
for the core:

- after every stop (`EVT_STOPPED`), reset, change of control and edit, and
  when a window shows bytes the cache does not have yet (it scrolled or
  opened);
- ten times a second while the core runs, once a second while it is paused
  (another client, or the core's own text IPC, may change it without an
  event);
- fifty times a second, running or paused, while a window with its **Live**
  box ticked is open.

A refresh sends its requests together without waiting for each: `REGS_GET`,
`MEM_INFO` and one `MEM_READ` per merged absolute range the open windows show
(visible rows only), then, with the registers back, one `MEM_READ` per range
anchored to PC or SP. The frontend goes on presenting frames meanwhile. The
core's server answers one read of a connection per frame boundary while it
runs, so a running refresh costs one frame period per request: while the
core runs, the reads are merged into at most two per view and phase, and
`MEM_INFO` is read every fifth refresh. One refresh is given up after 2 s;
a failed refresh is retried with backoff, the windows show **STALE** with the
reason, and an edit sent while a refresh is in flight drops that refresh.
Nothing is fetched while no window shows anything. A breakpoint stop on the core opens DevTools,
as a local one does. Edits (a register, a byte, Set PC) and steps are KCPC
requests; while another client holds control they are disabled, and the
reason shows on them. The instruction trace (Registers ▸ Trace) records on
the core's own machine: use the core's text IPC (`trace on`,
`trace dump <path>`). The T-state counter is not on the wire. ROM tinting
follows `MEM_INFO`: the lower ROM over &0000-&3FFF, the upper over
&C000-&FFFF (a 6128+ cartridge mapping elsewhere is not shown).

The breakpoint lists and the symbol table (beads-3sp.7) are copies of the
core's, read with `BP_LIST` and `SYM_LIST` (sent without waiting, like a
refresh) while a window shows them: the Breakpoints and Symbols windows, the
Disassembly's breakpoint markers and labels, the Memory Hex's watchpoint
tint and the Stack's labels. A copy is read again after the core's
`EVT_BREAKPOINTS_CHANGED` or `EVT_SYMBOLS_CHANGED` (the frontend subscribes
to the `DEBUG` event class), after the frontend's own edit, after a
reconnect, and the breakpoints after every stop, since the hit counts move
without an event; never on a timer. So an entry set on the core by its text
IPC or another client shows in the frontend, and a running breakpoint's hit
count shows at the next stop. The windows' edits (Add BP with its condition
and pass count, Add WP, Add IOBP, a row's X, the Clear buttons, the
Disassembly gutter and Ctrl+click, quick add by symbol name, Add symbol, a
symbol's X, Load .sym) are KCPC `BP_ADD`, `BP_DEL`, `BP_CLEAR`, `SYM_ADD`,
`SYM_DEL` and `SYM_LOAD` requests; while another client holds control they
are disabled with the reason, and a refusal (a condition the core cannot
parse, `LIMIT_REACHED` when the probe has no comparator left) shows as a
toast. The core parses a condition, not the frontend. The Add BP and Add
symbol forms keep what was typed until the core took the edit, so a refused
one can be corrected. Load .sym sends the path, made absolute, for the core
to read; Save .sym writes the copy the window shows to a file on the
frontend's side; both refuse a path with `..` in it. A lost connection
empties both copies. Until a copy has been read, and while its reads fail,
the window says so on a line of its own ("Reading the core's
breakpoints...", "STALE: ..." over an older copy).

The core names a breakpoint by its kind and address, an I/O breakpoint by
its port and mask (KCPC `BP_*`), where the frontend's own lists keep every
entry added and delete a watchpoint by its row. So in a frontend:

- an add is always sent, and replaces the entry of that name on the core,
  condition, pass count and hits included. Its note says so: "replaced the
  breakpoint at &4000 (if a = 1, pass 3)" when the window's copy is current
  (read, no re-read owed, no edit of the frontend's own on its way) and
  shows one there (`remote dbg ... add` answers `OK replaced=1`); "if the
  core held a breakpoint at &4000, this replaced it" when the copy is not
  current, so it cannot know (`OK may-have-replaced=1`); nothing when the
  current copy shows none there (`OK`). This holds for the Add form, quick
  add, the gutter, Add WP, Add IOBP and `remote dbg bp|wp|iobp add`;
- deleting one row deletes every entry of that name (two watchpoints at one
  address, set with the core's `wp add`, both go), and the note says so.

## Lifecycle

| Command | Description |
|---------|-------------|
| `ping` | Returns `OK pong` |
| `version` | Returns version string |
| `help [command]` | Lists all commands, or explains one |
| `disconnect` | Closes this connection; what follows it is not run |
| `gui` | Whether the program draws a window: `OK gui=1 ...`, or `gui=0` with `--headless` (`SDL_VIDEODRIVER=dummy` still counts as a window) |
| `telnet status` | The text console's port, and whether a client is connected |
| `commands` | The command names, one per line after `OK` |
| `metrics` | Timing averages of the last second, on one line: `frame_time_avg_us`, `display_time_avg_us`, `z80_time_avg_us`, `sleep_time_avg_us`, `audio_queue_avg_ms`, `audio_queue_min_ms`, `audio_underruns`, `audio_near_underruns` |
| `plugins` | The video plugins: `OK count=N`, then a line `idx=I name=...` for each; `idx` is the `scr_style` value |
| `quit [code]` | Exit emulator with given code (default 0, reported modulo 256 — all a process exit status carries, so `quit 256` is 0). Never asks about unsaved disk changes: a scripted quit has nobody to answer a dialog, so a disc's unsaved writes are saved as `disk eject` saves them |
| `pause` | Pause emulation |
| `run` | Resume emulation. `ERR 409 pause-lease-held` if a pause lease still owns the machine |
| `reset` | Hard reset the CPC (see the note on the start above) |

## Run tier

| Command | Description |
|---------|-------------|
| `tier [get\|status]` | Report requested/effective sub-cycle run tier and environment pin state |
| `tier set <auto\|fast\|wake\|soldered\|faithful>` | Change run-tier policy; rejected when `KONCPC_TIER`/`KONCPC_WAKE` pins it |

## Update check

The release check (`src/updater.h`) runs only in a release build's GUI
launch: `-H`, `--connect`, a scripted exit (`-E`, `-B`, `-a KONCPC_EXIT`),
`KONCPC_NO_DIALOGS` and `KONCPC_NO_UPDATE_CHECK` (the same truthiness rule:
unset, empty, `0`, `false`, `no` and `off` are off) each turn it off for that
launch. On Windows and Linux the release build runs its own checker; on
macOS release builds use Sparkle, and there `consent` and `last_check` come
from Sparkle's user defaults (`SUEnableAutomaticChecks`, the last check
date) rather than the `[updates]` section, which only mirrors them. The IPC
server is up before the updater starts, so shortly after launch `update
status` reports `enabled=0 consent=-1` until it does.

The check is asynchronous. `update check` moves `state` to `checking` before
it answers `OK`, so poll `update status` until `state` leaves `checking`
(to `uptodate`, `offer` or `couldnotcheck`; on macOS also back to `idle` when
Sparkle ends the cycle without a result). From IPC the check is always a
background one: on macOS it opens no window unless an update is found; then
Sparkle shows its own alert, as for a scheduled check (the menu and the
Settings "Check now" button open Sparkle's window from the start). An offer
found also shows as `state=offer`.

| Command | Description |
|---------|-------------|
| `update status` | `OK enabled=<0\|1> current=<X.Y.Z> consent=<-1\|0\|1> state=<idle\|checking\|uptodate\|offer\|couldnotcheck> latest=<X.Y.Z\|-> last_check=<unix>`. `current` is this build's version, `consent` the `[updates] check` setting (`-1` not asked yet), `latest` the release on offer (`-` when none), `last_check` the last successful check (0 if never) |
| `update check` | Starts one background check now (on macOS it opens no window unless an update is found; then Sparkle shows its own alert, as for a scheduled check), whatever the consent, sets `state=checking` and answers `OK` at once; poll `update status` until `state` is no longer `checking`. A check already running is not started twice. `ERR 409 updates-off` when `enabled=0` |

## Loading

| Command | Description |
|---------|-------------|
| `load <path>` | Load file by extension: `.dsk`/`.ipf`/`.raw` and the flux images `.scp`/`.hfe`/`.a2r` (all drive A — flux is drive-A only), `.cdt`/`.voc` (tape), `.sna` (snapshot), `.cpr`/`.xpr` (cartridge; `.xpr` = a PicoGX cart of up to 1.5 MB), `.bin` (IPC binary injection at 0x6000; the CLI equivalent is `--inject`; `ERR 500 load-bin` if the file is missing, empty or too big), or the first supported media member in a `.zip`. An unrecognised extension returns `ERR 415 unsupported`. A cartridge is swapped with the machine held and the machine is then reset to boot it, as the File menu does; one that is refused (`ERR 500 load-cpr`) leaves the cartridge in the port, and the machine, as they were. A disc that is refused (`ERR 500 load-disk`: no image, or a flux file with no flux in it) leaves drive A as it was too, the disc and its unsaved writes included; the binary protocol's `MEDIA_INSERT` does the same. A successful disk, tape, snapshot or cartridge load goes on the matching Recent list, as a File-menu load does, with the path made absolute first (a cwd-relative `load game.dsk` would otherwise persist an entry that opens nothing from another directory); the GUI then saves the config (as the menu does), a `--headless` run never rewrites the config file. While the Settings dialog is open the entry waits until it closes (saving then would persist the dialog's uncommitted edits) |

## Registers

### Z80 registers

A command that reads registers takes them between two frames. It answers
`ERR 503 busy` when the machine could not be had, and `ERR 503 shutting-down`
while the emulator quits. That goes for `regs`, `reg get`, `regs crtc`,
`regs ga`, `regs psg`, `stack` and `hash regs`.

| Command | Response |
|---------|----------|
| `regs` | `OK A=xx F=xx B=xx C=xx D=xx E=xx H=xx L=xx IX=xxxx IY=xxxx SP=xxxx PC=xxxx IM=x HALT=x` |
| `reg get <name>` | `OK xxxx` — names: A B C D E H L F I R IM HALT IFF1 IFF2 AF BC DE HL IX IY SP PC AF' BC' DE' HL' |
| `reg set <name> <value>` | `OK`. Every name `reg get` takes except `HALT`, which is `ERR 400 reg-read-only`: whether the CPU is halted is where it is in an instruction, not a register, and nothing in the core can change it without restarting the CPU. An unknown name is `ERR 400 bad-reg` |

### Hardware registers

| Command | Response |
|---------|----------|
| `regs crtc` | `OK R0=xx..R17=xx VCC=xx VLC=xx HCC=xx HSC=xx VSC=xx VMA=xxxx R52=xx SL=xx` — CRTC 6845 registers and internal counters. `SL` is the frame scanline; `R52` is the Gate Array 6-bit HSYNC line counter that raster interrupts fire from, not CRTC register 5 |
| `regs ga` | `OK MODE=x PEN=xx INK0=xx..INK16=xx ROM_CFG=xx RAM_CFG=xx SL=xx INT_DELAY=xx` — Gate Array state. `INT_DELAY` is the HSYNC countdown after a VSYNC (2, 1, 0) |
| `regs psg` | `OK R0=xx..R15=xx SELECT=xx CONTROL=xx` — AY-3-8912 sound chip registers |

## Memory

| Command | Response |
|---------|----------|
| `mem read <addr> <len> [--view=read\|ram] [--bank=N] [ascii]` | `OK <hex> [\|ascii\|]` — reads through Z80 banking; `len` is capped at 4 MiB (`ERR 400 len exceeds 4M`); `--bank=N` reads one physical 16K page, clamped to the configured RAM size |
| `mem write <addr> <hex>` | `OK` — writes the **banked RAM byte, never a paged-in ROM** (a real `mreq` write). This is NOT symmetric with `mem read`/`disasm`, which show the ROM overlay: writing under a mapped ROM (`0000-3FFF`, or `C000-FFFF` with upper ROM paged in) returns `OK` and changes nothing the CPU will execute. Verify with `disasm` at the same address. `<hex>` is two digits per byte (see Arguments), else `ERR 400 bad-hex`. |
| `mem cpu-read <addr> <len>` | Read through the CPU-visible memory path |
| `mem cpu-write <addr> <hex>` | Write through the CPU-visible memory path |
| `mem fill <addr> <len> <hex-pattern>` | `OK` — fill memory with repeating hex pattern |
| `mem compare <addr1> <addr2> <len> [--view=read\|ram]` | `OK diffs=N [addr:src:dst ...]` — compare two regions, up to 64 diffs listed |

Addresses and values accept decimal, `0x` hex, or `0b` binary.

### Bank access (mem read)

- Default: reads through `membank_read[]` (standard Z80 view — ROM overlays visible at 0x0000)
- `--view=ram`: the banked RAM byte, ROM overlays ignored. **Use this to poll a
  game variable.** An address under a paged-in ROM otherwise returns the firmware
  byte and appears to flicker as the OS banks ROM in and out (e.g. `&1AF1` reads
  as `&3E` from the 6128 OS ROM). `--view=write` is a deprecated alias.
- `search hex|text`, `mem find hex|text`, and `mem compare` accept the same
  `--view=ram` for the same reason; `search asm` / `mem find asm` always use the
  CPU view, since they disassemble code.
- An unrecognised `--view=` value is rejected with `ERR 400 bad-view (read|ram)`
  rather than silently falling back.
- `--bank=N`: reads raw from physical 16KB bank N (`pbRAM + N*16384`), ignoring current mapping

## Breakpoints

| Command | Description |
|---------|-------------|
| `bp add <addr> [if <expr>] [pass <N>]` | Add breakpoint, optionally conditional and/or with pass count Any other word after the address is `ERR 400 unknown-word`, `if` with nothing after it `ERR 400 bad-expr` |
| `bp del <addr>` | Remove breakpoint |
| `bp clear` | Remove all breakpoints |
| `bp list` | `OK count=N ADDR1 [if EXPR] [pass N hit M] ...` |

### Conditional breakpoints

A breakpoint can include an `if` clause with an expression (see [Expression Syntax](#expression-syntax) below). The breakpoint only fires when the expression evaluates to non-zero.

The optional `pass <N>` clause causes the breakpoint to skip the first N-1 hits — it fires on the Nth hit and every hit thereafter.

```bash
# Break at 0x0038 only when A > 0x10
echo "bp add 0x0038 if A > #10" | nc -w 1 localhost 6543

# Break at 0x4000 on the 100th hit
echo "bp add 0x4000 pass 100" | nc -w 1 localhost 6543

# Combined: conditional + pass count
echo "bp add 0x8000 if peek(#C000) = #FF pass 5" | nc -w 1 localhost 6543
```

## IO Breakpoints

Break on Z80 IN/OUT port access. Port matching uses a mask to support the CPC's incomplete address decoding.

| Command | Description |
|---------|-------------|
| `iobp add <port> [mask] [in\|out\|both] [if <expr>]` | Add IO breakpoint `port` is a number or four hex digits with `X` for any (else `ERR 400 bad-port`), `mask` a number up to &FFFF |
| `iobp del <index>` | Remove IO breakpoint by index |
| `iobp clear` | Remove all IO breakpoints |
| `iobp list` | `OK count=N PORT/MASK/DIR ...` |

When an IO breakpoint triggers, `wait bp` answers `OK PC=XXXX WATCH=0 IO=1 PORT=XXXX DIR=OUT VAL=XX`, or `... DIR=IN` with no `VAL` for an `IN` (the device has not answered yet when the breakpoint latches). `PORT` is the full 16-bit port the instruction addressed (`B` is its high byte for `IN r,(C)`/`OUT (C),r`), and `PC` is the CPU's program counter as `reg get PC` then shows it: just past the `IN`/`OUT` that made the access, not the port. The step and wait commands that report a stop elsewhere (`breakpoint-hit ...`) carry the same fields. This is what KCPC's `EVT_STOPPED` reports for the same stop (`reason` 4, the port as `addr`, `access` 1 for IN and 2 for OUT, the PC the registers show).

### Port shorthand

Use `X` in a 4-character hex port spec to wildcard nibbles:

| Shorthand | Port | Mask | Matches |
|-----------|------|------|---------|
| `7FXX` | 0x7F00 | 0xFF00 | Gate Array: pen, colour, screen mode, ROM and RAM banks (any low byte) |
| `BCXX` | 0xBC00 | 0xFF00 | CRTC register select |
| `FBXX` | 0xFB00 | 0xFF00 | FDC data register |
| `F5XX` | 0xF500 | 0xFF00 | PPI port B (VSYNC, tape input, printer busy) |
| `EFXX` | 0xEF00 | 0xFF00 | Printer port |
| `0xBC00 0xFF00` | 0xBC00 | 0xFF00 | Explicit port + mask form |

### Examples

```bash
# Break on any Gate Array OUT
echo "iobp add 7FXX out" | nc -w 1 localhost 6543

# Break when CRTC register 1 is selected
echo "iobp add BCXX out if value = 1" | nc -w 1 localhost 6543

# Explicit port and mask
echo "iobp add 0xF400 0xFF00 in" | nc -w 1 localhost 6543
```

## Stepping

| Command | Description |
|---------|-------------|
| `step [N]` | Single-step N instructions (default 1). Pauses first. `N` below 1 is `ERR 400 bad-count`. After 5 s it stops where it is: `ERR 408 timeout steps=<done> of <N>`; `ERR 503 shutting-down` when the emulator is quitting. |
| `step over [N]` | Execute N instructions, skipping over calls. A `CALL` is skipped with an ephemeral breakpoint at `pc+len`; an `RST` is stepped into and its frame finished instead, because the CPC firmware restarts (`&08`/`&10`/`&18`/`&28`) carry inline operands and do not resume at `pc+1`. Timeout: 5s for each call, 30s for all N. A breakpoint/watchpoint hit inside the skipped callee returns `OK breakpoint-hit`. `ERR 409 no-progress` when no machine is attached (both the CALL and RST paths); a callee that never returns is `ERR 408 timeout`. The `breakpoint-hit` body carries `WATCH=0`, or `WATCH=1 WP_ADDR=.. WP_VAL=.. WP_OLD=..` when a watchpoint caused the stop. |
| `step out` | Finish the current stack frame: run until a **taken** return (`RET`/`RET cc`/`RETI`/`RETN`, or a `POP rr : JP (rr)` computed return) fires at the frame depth the walk started from. Depth counting — not a stack-pointer threshold — is what makes a `POP` before the `RET`, an **untaken** `RET cc`, and an interrupt arriving mid-walk all safe. `CALL` callees are skipped at full speed via an ephemeral breakpoint; `RST` vectors are stepped through. Timeout: 5s. A breakpoint/watchpoint inside a skipped callee returns `OK breakpoint-hit` with `WATCH=0`, or `WATCH=1 WP_ADDR=.. WP_VAL=.. WP_OLD=..`, plus the usual debug context. Watchpoints are NOT evaluated on the single-stepped path, only inside skipped callees. `ERR 409 no-progress` only when no sub-cycle machine is attached, so nothing can retire. A frame that never returns is an honest `ERR 408 timeout` — deciding in advance whether it *would* return is undecidable, so the command does not pretend to. Code that unwinds by manual stack surgery (`LD SP,nn` mid-frame) is not tracked. |
| `step to <addr>` | Run until PC reaches addr (ephemeral breakpoint). Timeout: 5s. A breakpoint of your own armed AT `addr` is an arrival, not an interruption: `OK breakpoint-hit` (with `WATCH=`/`WP_*` as above). Any other breakpoint or watchpoint firing on the way returns `ERR 409 stopped-elsewhere breakpoint-hit ...` — the same polarity `wait pc` uses, so a client whose success test is "the reply starts with OK" cannot mistake an intervening stop for reaching `addr`. `ERR 409 no-progress` when no machine is attached; `ERR 503 shutting-down` if the server is torn down mid-walk. |
| `step frame [N]` | Advance N complete frames (default 1), then pause. Blocks until done. If something else stops the machine first (a breakpoint, a pause) the step is abandoned and the command returns. A pause lease held by another client for the length of one operation (a binary-protocol request, a GUI action) is not such a stop: the step waits it out and still runs exactly N frames. `ERR 409 frame-step-busy` while another frame step holds the one frame-step counter (another connection's `step frame`/`wait vbl`/key tap, or a binary-protocol `STEP` frames); the other step is left as it was . `ERR 503 shutting-down` when the emulator is quitting |

## Waiting

`wait pc`, `wait mem` and `wait vbl` resume emulation, block until the condition
or the timeout, then pause. `wait bp` changes nothing: it neither starts nor
stops the machine, it waits for a hit of the machine as it runs, so send `run`
first.

| Command | Description |
|---------|-------------|
| `wait pc <addr> [timeout_ms]` | Run until the CPU reaches `addr`, then pause there. Exact: a one-shot breakpoint stops on the instruction, so code that only passes through `addr` is caught every time. `ERR 408 timeout` if it is not reached; `ERR 409 stopped-elsewhere` (with the `WATCH=` detail) when a breakpoint or watchpoint stops the machine somewhere else first — a breakpoint of your own armed AT `addr` is an arrival and returns `OK breakpoint-hit`. `ERR 503 shutting-down` if the server is torn down mid-wait, so a long wait never holds up process exit. A pause and resume by someone else (the `-i` injection) does not end the wait; a pause that leaves the CPU standing on `addr` ends it with `OK` |
| `wait mem <addr> <value> [mask=0xFF] [timeout_ms]` | Wait until memory matches |
| `wait bp [timeout_ms]` | Wait for any breakpoint hit. Returns `OK PC=xxxx WATCH=0\|1` (an IO breakpoint stop: `WATCH=0 IO=1 PORT=xxxx DIR=IN\|OUT [VAL=xx]`) only after the epoch-validated pause transaction has committed. A later `run` invalidates an older staged stop, and drops the hit of a stop nobody collected: the answer is never for a stop the machine has been run out of. Only hits from the current arming are reported |
| `wait vbl <count> [timeout_ms]` | Run until N vertical blanks (frames of emulation) have passed, then pause at the frame boundary — from a paused machine exactly the frames `step frame <count>` runs; from a running one the frame in flight is the first blank. Counted in emulated frames, not wall time, so an unpaced (`system.limit_speed=0`) machine finishes sooner and a loaded host later. `count` must be ≥ 1 (`ERR 400`). Without `timeout_ms` the deadline is `count × 20ms + 5000ms` (the real-time length plus slack; `20ms` grows to `80ms / speed` at a `system.speed` below 4). `ERR 409 stopped-elsewhere` (with the `WATCH=` detail) when a breakpoint or watchpoint stops the machine first; the hit stays latched for `wait bp`. A pause and resume by someone else only delays the count. `ERR 409 frame-step-busy` while another frame step runs (see `step frame`) |

Default timeout: 5000ms. Returns `ERR 408 timeout` on expiry.

## Hashes

CRC32 hashes for CI regression testing.

| Command | Response |
|---------|----------|
| `hash frame` | `OK crc32=DEADBEEF frame=N paused=0\|1 width=768 height=272 stride=2304 format=rgb24` — CRC32 of the machine's canonical frame: the RGB24 bytes KCPC `FB_INFO` describes, 272 rows of 2304 bytes, top row first, before any scaling, scanlines or video style. The copy is taken between two frames (on a running machine by the frame runner at the next frame boundary, on a stopped one at once), never beside a running frame. `frame` is the count of frames completed when it was taken (the `frame` of KCPC stamps and `EVT_FRAME`), `paused` whether the machine was stopped. The same machine state hashes the same in the GUI build, `-H` and the UI-free build, whatever the window scale. Run by an `event` (on the frame runner, inside its frame) it copies the frame there and then, without waiting for a boundary. `ERR 503 no-machine` before the machine is built, `ERR 503 shutting-down` while the core shuts down, `ERR 503 busy` when no boundary came and the machine could not be borrowed either |
| `hash vram` | `OK crc32=DEADBEEF` — the same CRC32 as `hash frame`, in the old one-field reply. (Before beads-0ir.1 it hashed the host surface the frame is blitted into, which depended on the window scale and the build.) |
| `hash mem <addr> <len>` | `OK crc32=DEADBEEF` — CRC32 of memory range |
| `hash regs` | `OK crc32=DEADBEEF` — CRC32 of packed register state. `ERR 503 busy\|shutting-down` as for `regs` |

## Screenshots & Snapshots

| Command | Description |
|---------|-------------|
| `screenshot [path]` | Save the machine's canonical frame (the bytes `hash frame` hashes) as a PNG, each row shown twice: 768x544 RGBA in every build, whatever the window scale, scanline setting or video plugin. Copied between two frames, so a running machine gives one whole frame, never rows of two. With no path, the file goes to the screenshot directory under a timestamped name (as F3), with the same errors. `ERR 503 <why>` when the frame cannot be copied (`no-machine`, `shutting-down` or `busy`, as for `hash frame`), `ERR 500 write-failed` when the file cannot be written |
| `repaint [--screenshot <path>]` | Draw the screen again from the CRTC registers and video memory as they are now, without running the CPU; with a path, also save it as a PNG. `ERR 408 timeout` when no frame was drawn in time |
| `screenshot window <path>` | Save the picture the video style keeps (its software scaler applied) on the next rendered frame: before the window scales it, without the CRT shader and without the UI. The UI-free build has no window: `ERR 503 no-window` `--headless` answers the same, at once. `OK` once the file is written; `ERR 500 write-failed` when it could not be, `ERR 504 timeout` when no frame was drawn within 5 s |
| `snapshot save <path>` | Save emulator state (.sna). `ERR 500 snapshot-save` when it cannot be written, which includes a path that exists and is no file |
| `snapshot load <path>` | Load emulator state (.sna). A successful load goes on the snapshot Recent list, as `load` does |

## Watchpoints

Memory access breakpoints. Trigger on read, write, or both within an address range.

| Command | Description |
|---------|-------------|
| `wp add <addr> [len] [r\|w\|rw] [if <expr>] [pass <N>]` | Add watchpoint. Default: length 1, type rw. Length 1-65535; a word that is none of these is refused |
| `wp del <index>` | Remove watchpoint by index |
| `wp clear` | Remove all watchpoints |
| `wp list` | `OK count=N idx:ADDR+LEN/TYPE[if ...][pass N] ...` |

When a watchpoint triggers, the breakpoint hit response includes: `OK PC=XXXX WATCH=1 WP_ADDR=XXXX WP_VAL=XX WP_OLD=XX`. `WP_ADDR` is the watched address the access hit; `PC` is the CPU's program counter, just past the instruction that made the access (as `reg get PC` shows it), never the watched address. Further watched accesses the same instruction makes are absorbed into that one stop and are not counted toward pass counts. An IO breakpoint stop is `WATCH=0 IO=1 ...` (see IO breakpoints above), not a watchpoint.

Watchpoint conditions can use the special variables `address`, `value`, and `previous` to inspect the access that triggered. For a write, `value` is the byte being written and `previous` the byte it replaces; for a read, `value` is the byte read. An IO breakpoint's condition sees the port as `address` and, for an `OUT`, the byte sent as `value` (an `IN` has no value yet when the breakpoint is judged).

```bash
# Break on any write to screen memory (first 256 bytes)
echo "wp add 0xC000 256 w" | nc -w 1 localhost 6543

# Break only when writing values > 0x80
echo "wp add 0x4000 1 w if value > #80" | nc -w 1 localhost 6543
```

## Symbols

Load, manage, and query the global symbol table. Symbols appear in disassembly output and stack traces.

| Command | Response |
|---------|----------|
| `sym load <file>` | `OK loaded=N` — merge symbols from .sym file. `ERR 400 not-a-file` for a directory or a pipe, `ERR 400 file-too-large` above 16 MB |
| `sym add <addr> <name>` | `OK` |
| `sym del <name>` | `OK`, also when there is no such symbol. The name is matched as in `sym lookup` |
| `sym list [filter]` | `OK count=N\n  ADDR NAME\n ...` — optional substring filter |
| `sym lookup <addr_or_name>` | `OK <name>` or `OK <addr>` — bidirectional lookup. A name spelt exactly so comes first, then one that differs only in case (the first in sort order when several do) |

```bash
echo "sym add 0x0038 irq_handler" | nc -w 1 localhost 6543
echo "sym lookup irq_handler" | nc -w 1 localhost 6543   # → OK 0038
echo "sym lookup 0x0038" | nc -w 1 localhost 6543         # → OK irq_handler
```

## Memory Search

| Command | Description |
|---------|-------------|
| `mem find hex <start> <end> <hex-pattern> [--view=read\|ram]` | Search for hex bytes. `??` = wildcard byte. Max 32 results. |
| `mem find text <start> <end> <string> [--view=read\|ram]` | Search for ASCII text. Quotes optional. |
| `mem find asm <start> <end> <pattern>` | Search for Z80 instructions. `*` = operand wildcard. Case-insensitive. Always CPU view. |

```bash
# Find CALL 0x0038 instructions (CD 38 00)
echo "mem find hex 0x0000 0xFFFF CD3800" | nc -w 1 localhost 6543

# Find "AMSTRAD" in memory
echo "mem find text 0x0000 0xFFFF AMSTRAD" | nc -w 1 localhost 6543

# Find all LD (*),HL instructions
echo "mem find asm 0x0000 0xFFFF ld (*),hl" | nc -w 1 localhost 6543
```

## Call Stack

| Command | Response |
|---------|----------|
| `stack [depth]` | `OK depth=N\n  SP+0: XXXX [call] label\n ...`. `ERR 503 busy\|shutting-down` as for `regs` |

Walk from SP upward, reading 16-bit words. Default depth: 16, max: 128.

Each entry is heuristically checked: if the instruction *before* the potential return address is a CALL or RST, the entry is marked `[call]`. Symbol names are included when the global symbol table has a match.

```bash
echo "stack 8" | nc -w 1 localhost 6543
```

## Disassembly

| Command | Response |
|---------|----------|
| `disasm <addr> <count> [--symbols]` | `OK\n<line1>\n<line2>\n...` — disassemble N instructions (`count` capped at 64K, else `ERR 400 count exceeds 64K`). With `--symbols`, show labels and replace hex targets with symbol names. |
| `disasm follow <addr>` | Recursive disassembly following jumps and calls from entry point. Includes symbol labels. |
| `disasm refs <addr>` | Cross-reference search: find all CALL/JP/JR instructions targeting addr. Max 100 results. |

## Assembler

The source DevTools' Assembler window edits, assembled into memory.

| Command | Description |
|---------|-------------|
| `asm text <source>` | Replace the source with the rest of the command |
| `asm load <path>` | Replace it with a file |
| `asm source` | Print it |
| `asm assemble` | Assemble it and write the bytes: `OK bytes=N start=XXXX end=XXXX [warnings=N]`, where `end` is the address behind the last byte. The labels are added to the [symbols](#symbols) as they are spelt in the source; `EQU` and `DEFL` constants are not. With an error nothing is written: `ERR asm N errors` |
| `asm errors` | Assemble without writing: `OK no-errors`, or one `line=N <message>` per error; warnings follow |
| `asm symbols` | Every name and its value, constants included, in upper case: `OK START=4000 ...` |

## Input Replay

### Key names

Named keys: `ESC` `RETURN`/`ENTER` `SPACE` `TAB` `DEL` `COPY` `CONTROL`/`CTRL` `SHIFT`/`LSHIFT`/`RSHIFT` `UP` `DOWN` `LEFT` `RIGHT` `CLR` `F0`-`F9`

Single characters work directly: `A`-`Z`, `a`-`z`, `0`-`9`, punctuation.

### Commands

| Command | Description |
|---------|-------------|
| `input keydown <key>` | Press and hold key in matrix. Works even when paused. |
| `input keyup <key>` | Release key from matrix. |
| `input key <key> [hold=N]` | Tap: press, hold N frames (default 2), release. Blocks. The hold counts only frames that *began* with the key down, i.e. frames whose keyboard scan could see it — the frame already running when the tap arrives does not count — so the firmware scans a default tap at least twice. The hold rides on the frame-step counter: `ERR 409 frame-step-busy`, with nothing pressed, while another frame step runs (see `step frame`). |
| `input chord <M+K> [hold=N]` | Atomic modified tap (`CTRL`/`SHIFT` modifiers and one key, all down in one write), held the same way as `input key`. |
| `input type <text>` | Queue text through the AutoTypeQueue (same path as `autotype`). Returns `OK` at once; drains over subsequent keyboard scans (see `autotype status`). `~KEY~` tokens and newlines supported. |
| `input joy <n> <dir>` | Joystick N (0 or 1). Directions: `U`/`UP` `D`/`DOWN` `L`/`LEFT` `R`/`RIGHT` `F`/`F1`/`FIRE1` `F2`/`FIRE2`. Prefix `-` to release. `0` releases all. |
| `input mouse move <dx> <dy>` | Relative mouse motion (mickeys) fed to the AMX/Symbiface mouse. Requires a mouse device enabled (`input.amx_mouse=1` or `peripheral.symbiface=1`), else `ERR 409`. |
| `input mouse button <L\|M\|R> <down\|up>` | Press/release one mouse button. |
| `input mouse buttons <mask>` | Set the whole SDL button mask at once (Left=1, Middle=2, Right=4). |
| `input gun move <x> <y>` | Aim the light gun, in pixels of the window that shows the CPC screen. Without a window (`--headless`, the UI-free build, or a GUI build whose video did not start) they are pixels of the picture `screenshot` saves: `x` 0-767, `y` 0-543. Requires a light gun (`input.lightgun`), else `ERR 409`. |
| `input gun trigger <down\|up>` | Press or release the gun's trigger (with the Trojan gun, joystick 0's Fire 1 too). |
| `input state [row]` | The keys held now: `OK held=<names>` (`(none)` for none), or for one matrix row (0-9) `OK row<N>=0x<byte> held=<names>`; a 0 bit is a pressed key. |

> **Note:** `input type` routes through the same AutoTypeQueue as `autotype`, so WinAPE `~KEY~` tokens (`~ENTER~`, `~PAUSE n~`, `~SEMICOLON~`, ...) and newlines work identically in both commands.
>
> Both return `OK` before the text has been typed — it drains over the following keyboard scans. Put the `~RETURN~` in the same call rather than following up with a separate `input key RETURN`: that tap is applied immediately and can land before the queued text has finished.

### Example: Type and run a BASIC program

```bash
echo "wait vbl 150"                         | nc -w 10 localhost 6543
echo 'input type "10 PRINT CHR$(42)~RETURN~"' | nc -w 1 localhost 6543
echo 'input type "RUN~RETURN~"'               | nc -w 1 localhost 6543
# Typing takes a while: run until the queue is empty, then let it finish
until echo 'autotype status' | nc -w 1 localhost 6543 | grep -q 'OK idle'; do
  echo 'step frame 50' | nc -w 5 localhost 6543
done
echo "step frame 50"                        | nc -w 5 localhost 6543
echo "screenshot /tmp/result.png"           | nc -w 1 localhost 6543
```

## Instruction Trace

Ring-buffer recording of Z80 instruction execution.

| Command | Description |
|---------|-------------|
| `trace on [buffer_size]` | Enable tracing. Default buffer: 65536 entries. 1-16777216, else `ERR 400`; `ERR 500` when there is no memory for it. |
| `trace off` | Disable and free buffer. |
| `trace status` | `OK active=0\|1 entries=N` |
| `trace dump <path>` | Write trace to text file. Format: `ADDR OPCODE A=xx F=xx BC=xxxx DE=xxxx HL=xxxx SP=xxxx` `ERR 500 trace-dump-failed` when it cannot all be written |
| `trace on_crash <path>` | Enable tracing and auto-dump on breakpoint hit. |
| `trace <n>` | Step-trace (max 65536): pause, execute N instructions one at a time, print one line per retired instruction, then leave the machine stopped. Reply: `OK count=N` (the lines that follow, which is fewer than asked when ` truncated=1` is also present), then one line each: `  PC: BYTES MNEMONIC SP=xxxx (+d) A=xx F=xx BC=xxxx DE=xxxx HL=xxxx IX=xxxx IY=xxxx banks[ROMlo,RAM1,RAM2,ROMup]`. Registers and `banks[...]` are post-step; the SP delta annotates stack changes (e.g. `(-2)` on PUSH, signed 16-bit so wraparound still reads correctly). `banks[...]` labels each 16K slot by what a CPU read there answers from, decoded by the memory device itself: `ROMlo` (firmware), `ROMup` (built-in upper ROM), `ROM<n>` (expansion ROM n, e.g. `ROM7` = AMSDOS), `CART<n>` (Plus cartridge page n, including the RMR2-relocated low ROM: the bank, 0-31, on a `.cpr`; 32 × block + bank, 0-95, on a PicoGX `.xpr` of more than 32 pages, so `CART33` is bank 1 of the second block), `ASIC` (Plus register page at &4000), or `RAM<page>` (the PAL page, 0-7: pages 4-7 are the selected expansion bank's, and the bank itself is not shown, so two 512K banks label alike). Expansion overlays that answer reads on top of this decode (Multiface II RAM/ROM, the M4 board's ROM windows) are not shown in `banks[...]`. A step that was an interrupt entry rather than the instruction at PC prints `<INT IM0>`/`<INT IM1>`/`<INT IM2>`/`<NMI>` in the mnemonic column with no bytes; its PC is the address interrupted, and the next line starts at the handler. Bounded by count and by a 5 s wall-clock budget (the server runs one command at a time for all its clients and the pause lease is held throughout): on expiry the lines traced so far come back with `truncated=1`. Worst case is ~65536 lines of ~130 bytes (~8.5 MB). Breakpoints are not honored mid-trace (same as `step in`). `<n>` must start with a digit, `+`, `-` or a `$`/`#`/`&` prefix, so a keyword made only of hex letters is never read as a count; extra arguments are `ERR 400 usage`. After `$`/`#`/`&` the rest is hex (anything else in it is `ERR 400 bad-count`). Otherwise `0x` is hex, a leading `0` is octal (`010` is 8), and anything else is decimal; if that does not consume the whole token it is re-read as bare hex, so `1A` is 26 and `1e3` is 0x1E3. A sign is accepted (`+5` is 5); a count below 1 or too big for an int is `ERR 400 bad-count`, above 65536 is `ERR 400 too-many`. Unlike `trace on`, it does not touch the trace ring buffer (`trace status`/`trace dump` are unaffected), and its line format is its own: `trace dump` writes `ADDR OPCODE A=.. F=.. BC=.. DE=.. HL=.. SP=..` with registers as captured by the recorder, without bytes, disassembly, IX/IY, SP delta or bank map. |

## Frame Dumps

| Command | Description |
|---------|-------------|
| `frames dump <pattern> <count> [delay_cs]` | Advance N frames, saving output. If pattern ends in `.gif`, produces an animated GIF of the machine's canonical frame (the bytes `hash frame` hashes), each row shown twice: 768x544 in every build. Otherwise, saves a PNG per frame, as `screenshot` does (768x544, the frame that step stopped on). Max 10000 frames. A breakpoint that fires mid-recording ends it there: the reply counts the frames actually recorded (`OK frames=N` / `OK saved=N`) and the machine stays stopped for `wait bp`. A frame that cannot be copied is a failure, not a short recording: no GIF is written (the PNGs already saved stay) and the reply is `ERR 503 <why> frames=N of M` (N frames recorded of the M asked for; `<why>` is `no-machine`, `shutting-down` or `busy`, as for `hash frame`), and the same reasons without the count refuse a recording before its first frame. `ERR 409 frame-step-busy` while another frame step runs (see `step frame`); one that takes the counter mid-recording ends the recording there. `delay_cs` is a GIF's time per frame in 1/100 s, 1-65535 (default 2), else `ERR 400`. A frame the GIF cannot take ends it with nothing written: `ERR 500 gif-frame-failed frames=N of M`. A PNG that cannot be written ends the dump: `ERR 500 write-failed saved=N of M`. |

**PNG mode** (default): Pattern uses printf `%d`/`%04d` for frame number, or `_NNNN.png` is appended. Returns `OK saved=N`.

**GIF mode**: When the path ends in `.gif`, all frames are encoded into a single optimized animated GIF with LZW compression and delta encoding. The optional `delay_cs` parameter sets inter-frame delay in centiseconds (default 2 = 50fps, matching CPC VBL rate). Returns `OK frames=N`.

### Examples

```bash
# PNG series
echo "frames dump /tmp/frame_%04d.png 50" | nc -w 30 localhost 6543

# Animated GIF at 50fps (default)
echo "frames dump /tmp/recording.gif 100" | nc -w 60 localhost 6543

# Animated GIF at 10fps for slow-motion review
echo "frames dump /tmp/slowmo.gif 50 10" | nc -w 30 localhost 6543
```

## DevTools

| Command | Description |
|---------|-------------|
| `devtools` | Open the developer tools. Idempotent: sending it again leaves them open, so it never toggles them shut (the F12 key does toggle). `devtools off` closes them |
| `devtools on\|off` | Show or hide them explicitly |
| `devtools show <name>` / `devtools hide <name>` | Open or close one window: `registers`, `disassembly`, `memory_hex`, `stack`, `breakpoints`, `symbols`, `session_recording`, `gfx_finder`, `silicon_disc`, `asic`, `disc_tools`, `data_areas`, `disasm_export`, `video_state`, `audio_state`, `recording_controls`, `assembler`, `drive_sound_lab`. `ERR 404 unknown window` otherwise |

A build without the developer tools (`make KONCPC_MODERN_UI=0`, the UI-free
core) answers `ERR 503 no-ui` to every form of `devtools`, since there is no
window to open. Everything else the DevTools show stays reachable over IPC:
`regs`, `disasm`, `mem`, `sym`, `bp`/`wp`, and `asm`, whose source text is
owned by the emulator, not by the Assembler window.

## Event System

Register IPC commands to execute automatically on triggers.

### Triggers

| Trigger | Syntax | Description |
|---------|--------|-------------|
| PC match | `pc=0xADDR` | Fires when Z80 PC reaches address |
| Memory write | `mem=0xADDR` or `mem=0xADDR:VAL` | Fires on write to address (optionally matching value) |
| VBL interval | `vbl=N` | Fires every N vertical blanks |

`pc=` and `mem=` ride the board's bus probe, the comparators breakpoints and
watchpoints use: `pc=` matches the opcode fetch at the address, `mem=` a CPU
write to it (an IPC `mem write` is not a CPU write and does not trigger it).
The command runs on the emulation thread while the machine is parked at that
access, mid-frame, so `regs` or `mem read` see the CPU where it fired. The
machine is not paused: a `pause` command stops it at the end of that frame,
and a breakpoint is the way to stop at the address itself.
While any such event is armed the board runs per-cycle, at the same cost as a
breakpoint; with none armed it costs nothing. The probe holds 32 exec and 16
watch addresses in total, shared with breakpoints and watchpoints.

### Commands

| Command | Description |
|---------|-------------|
| `event on <trigger> <command>` | Add persistent event. Returns `OK id=N`. |
| `event once <trigger> <command>` | Add one-shot event (removed after first fire). |
| `event off <id>` | Remove event by ID. |
| `event list` | List all events with triggers and commands. |

An event command runs on the frame runner, mid-frame, and its reply goes
nowhere. A command that waits for frames to run, or for the main loop between
them, would wait for the frame that is running it. Those are refused when the
event is registered, with `ERR 409 not-from-event`: `step`, `wait`, `repaint`,
`input key`, `input chord`, `frames dump`, `screenshot window`, `trace <n>`,
`config save`, `config apply` and `profile load`. `input keydown`/`keyup`,
`autotype` and `screenshot <path>` do not wait and work. `vbl=N` needs an N of
at least 1.

### Examples

```bash
# Screenshot every 50 frames
echo "event on vbl=50 screenshot /tmp/periodic.png" | nc -w 1 localhost 6543

# One-shot: screenshot when PC reaches entry point
echo "event once pc=0x8000 screenshot /tmp/entry.png" | nc -w 1 localhost 6543

# Log memory writes to screen memory
echo "event on mem=0xC000 hash vram" | nc -w 1 localhost 6543
```

## Expression Syntax

Expressions are used in conditional breakpoints (`bp add ... if <expr>`),
watchpoints (`wp add ... if <expr>`), and IO breakpoints
(`iobp add ... if <expr>`). The syntax is inspired by WinAPE.

Unknown identifiers and unknown function names are **refused at arm time**
(`ERR 400 bad-expr: unknown name '…'`). They never evaluate as a silent `0`.

### Operators (lowest to highest precedence)

| Operator | Description |
|----------|-------------|
| `or` | Bitwise OR |
| `xor` | Bitwise XOR |
| `and` | Bitwise AND (`&` after a complete operand is the same operator) |
| `<` `<=` `=` `==` `>=` `>` `<>` `!=` | Comparison (returns -1 for true, 0 for false) |
| `+` `-` | Addition, subtraction |
| `*` `/` `mod` | Multiplication, division, modulo (`%` after a complete operand means `mod`) |
| `not` | Logical NOT (unary): nonzero → 0, zero → -1 |

All operations are 32-bit signed integers and wrap around. Division by zero
returns 0. An expression nests at most 64 levels deep and has at most 1000
numbers, names and operators; a longer one is refused like any other bad one.

**Precedence trap:** `and` binds looser than comparisons — write
`(f & 0xFF) >= 0`, not `f & 0xFF >= 0`.

### Number literals

| Format | Example |
|--------|---------|
| Decimal | `42` |
| Hex (`#` or `&` or `$` or `0x`) | `#FF`, `&FF`, `$FF`, `0xFF` |
| Binary (`%` or `0b`) | `%10110`, `0b10110` |

In value position, `&` / `%` are still the CPC hex / binary prefixes
(`f & &41`, `%101`). After a complete operand they are `and` / `mod`
(`f & 1`, `a % 2`).

### Variables

**Z80 registers:** `A` `B` `C` `D` `E` `H` `L` `F` `I` `R` `IM` `IFF1` `IFF2` `AF` `BC` `DE` `HL` `IX` `IY` `SP` `PC` `IXh` `IXl` `IYh` `IYl`

**Shadow registers:** `AF'` `BC'` `DE'` `HL'`

**Flags (F bits as 0/1):** `carry` `nsub` `parity`/`overflow` `halfcarry` `zero` `sign`

**Context variables:** `address` (hit address), `value` (data value), `previous` (previous value for watchpoints), `mode` (access mode). In an execution-breakpoint condition, `pc` is the breakpoint's own address (the hit identity), not a mid-fetch PC.

### Functions

| Function | Description |
|----------|-------------|
| `peek(addr)` | Read byte from memory at addr |
| `byte(val)` | Low byte (val AND 0xFF) |
| `hibyte(val)` | High byte ((val >> 8) AND 0xFF) |
| `word(val)` | Low word (val AND 0xFFFF) |
| `hiword(val)` | High word ((val >> 16) AND 0xFFFF) |
| `ay(reg)` | Read AY-3-8912 (PSG) register 0-15 |
| `crtc(reg)` | Read CRTC 6845 register 0-17 |
| `timer_start(id)` | Start debug timer, returns 0 |
| `timer_stop(id)` | Stop debug timer, returns elapsed microseconds |

### Examples

```
A > #10 and B <> 0
peek(HL) = #C9
PC >= #8000 and PC < #C000
byte(BC) = #7F and hibyte(BC) = #F4
ay(7) and %00111111
```

## Debug Timers

Measure elapsed T-states between code points. Timers are triggered via expression functions in conditional breakpoints.

| Command | Description |
|---------|-------------|
| `timer list` | `OK count=N id=1 count=5 last=123 min=100 max=200 avg=145 ...` |
| `timer clear` | `OK` — remove all timers |

Timer values are reported in microseconds (T-states / 4, since the CPC runs at 4 MHz).

### Example: Measure interrupt handler duration

```bash
# Start timer 1 when entering interrupt handler at 0x0038
echo "bp add 0x0038 if timer_start(1)" | nc -w 1 localhost 6543

# Stop timer 1 when hitting the RETI at 0x0052
echo "bp add 0x0052 if timer_stop(1)" | nc -w 1 localhost 6543

# Run for a while, then check timers
echo "step frame 500" | nc -w 30 localhost 6543
echo "timer list" | nc -w 1 localhost 6543
```

Note: `timer_start()` always returns 0 and `timer_stop()` returns the elapsed microseconds, so `if timer_start(1)` evaluates to false and the breakpoint doesn't actually pause — it just starts/stops the timer as a side effect. To also break, use `if timer_start(1) or 1`.

## Auto-Type

WinAPE-compatible auto-type with special key syntax.

| Command | Description |
|---------|-------------|
| `autotype <text>` | Queue text for typing. Supports `~KEY~` syntax for special keys (e.g. `~ENTER~`, `~SHIFT~`). `ERR 400` when 262144 key actions would be queued with it, or for a `~PAUSE n~` above 180000 frames (an hour) |
| `autotype status` | `OK active: N actions remaining` or `OK idle` |
| `autotype clear` | Cancel pending auto-type queue. The key being typed is let go. |

> A literal `;` cannot appear in `<text>` for `autotype` or `input type`: the
> IPC line parser splits every raw line on `;` for command chaining before
> either command ever sees its text argument, so anything after the `;` is
> parsed as a separate (usually unrecognized) command instead of being
> typed. Use the `~SEMICOLON~` token to type the character without putting
> a literal `;` on the wire — it doesn't trigger the chain-splitter and
> doesn't affect chaining after the autotype/input type call itself.

> `~+SHIFT~` and `~+CTRL~` hold the key down for every key typed after them,
> until `~-SHIFT~` or `~-CTRL~`: `~+CTRL~~+SHIFT~~ESC~~-SHIFT~~-CTRL~` is the
> CPC's own reset. `~ENTER~` is the RETURN key; the keypad's ENTER and full
> stop are `~KP_ENTER~` and `~KP_DOT~`.

```bash
echo 'autotype 10 PRINT "HELLO"~ENTER~RUN~ENTER~' | nc -w 1 localhost 6543

# A literal semicolon in a typed BASIC line (e.g. `PRINT A~SEMICOLON~B`)
echo 'autotype PRINT A~SEMICOLON~B~ENTER~' | nc -w 1 localhost 6543
```

## Disc Management

File-level and sector-level access to DSK disc images.

### Disc Commands

| Command | Description |
|---------|-------------|
| `disk formats` | `OK data vendor system ...` — list available format names |
| `disk format <A\|B> <format_name>` | Format drive with named format. Failed live-FDC push rolls the host view back |
| `disk new <path> [format] [sector\|flux] [--force]` | Create a blank disc (default: `data sector`). Flux backing is chosen at creation because discarded flux cannot be reconstructed later . A file already at `<path>` is `ERR 409 file-exists`; add `--force` to replace it |
| `disk ls <A\|B>` | List AMSDOS files on drive. Returns `name size [R/O] [SYS]` per line |
| `disk cat <A\|B> <filename>` | Read file contents as hex (strips AMSDOS header). Returns `OK size=N\nhex...` |
| `disk get <A\|B> <filename> <local_path>` | Extract file to local filesystem |
| `disk put <A\|B> <local_path> [cpc_name] [auto\|basic\|binary\|ascii]` | Write local file to disc (auto-generates CPC name if omitted; host files over 1 MiB are refused). The last word picks the file type: `basic` = AMSDOS header type 0 (tokenised program), `binary` = header type 2 (load/exec 0), `ascii` = no header, as `SAVE"x",A` writes it (bare LF becomes CR LF, a leading UTF-8 BOM is dropped, the text ends at the first ^Z and one ^Z is written after it), so `RUN"` tokenises it. Default `auto`: a file that already starts with a plausible AMSDOS header — valid checksum, a real file type, and a length that fits the bytes after the header — is written unchanged (the checksum alone accepts 69 zero bytes, so a zero-prefixed binary is NOT mistaken for a headered one); otherwise the extension decides (the host file's, or the CPC name's when the host one is not `.bas`/`.txt`/`.asc`): `.txt`/`.asc` → ascii; `.bas` → basic if it holds any 0x00 byte (every tokenised program does), ascii if not (a listing); anything else → binary. A lone type word is the type, not a CPC name. Failed live-FDC push rolls the host view back |
| `disk rm <A\|B> <filename>` | Delete file from disc. Failed live-FDC push rolls the host view back |
| `disk info <A\|B> <filename>` | `OK type=basic\|binary\|protected load=XXXX exec=XXXX size=N` — AMSDOS header info |
| `disk status <A\|B>` | `OK present=0\|1 backing=empty\|sector\|flux\|physical can_dsk=0\|1 can_scp=0\|1 can_hfe=0\|1` — same save caps the File menu uses |
| `disk save <A\|B> <path> [dsk\|scp\|hfe]` | Write the **live FDC medium** (not a stale host `t_drive`). Default `dsk`. `ERR 409 save-format-unavailable` when caps forbid the format (flux is drive-A-only). `ERR 404 empty-drive` for `dsk` on an empty drive. `ERR 500 <reason>` on a genuine write failure (bad path, disk full, I/O error), and a file already there keeps its contents. Traversal (`..`) rejected. The file is a copy: a disc made with `disk format`, which has no file of its own, does not take this one, so its later writes go where `disk eject` saves them and never into the copy |
| `disk eject <A\|B>` | Unmount the drive (`dsk_eject`). No GUI confirm. Dirty media follows the File-menu flush-on-eject path: the disc's unsaved writes go back to the file it was loaded from, a flux `.scp` or `.hfe` included. The disc is saved under a free name beside that file instead (`<name>.dsk`, or `<name>-2.dsk`, `-3` ... when that name is taken; flux as `.scp` or `.hfe`) when the file is a `.zip`, is read-only, was replaced by another program since the load, or is a flux dump that cannot be written again without losing a part (`.ipf`, `.raw`, `.a2r`, two-sided dumps), and in the screenshot folder (`sdump_dir`) when nothing can be written there either or the disc never had a file. That new file goes on the Recent list and is named on the screen and in the log. A disc that can be saved nowhere (a full disk) is kept in memory and tried again every ten seconds and at exit; loading its file again puts it back in the drive. Reply: `OK` when there was nothing to save or the disc's own file has it, `OK saved="<path>"` (absolute, escaped as in `cart status`) when another file has it, `OK unsaved=1` when it is kept in memory only |

With [Ultra drive selection](../INSTALL.md#choosing-floppy-drives-a-and-b),
`backing=physical` means the drive backend is attached. Use the guest 765
SENSE DRIVE STATUS command to check medium readiness. Image operations
on a disabled or physical drive return `ERR 409`. They cannot format,
eject, read or write physical media. All three image export capabilities
are zero on these drives.

### Sector Commands

| Command | Description |
|---------|-------------|
| `disk sector read <drive> <track> <side> <sector_id>` | Read raw sector data as hex: the size its `N` gives, or as much of it as the image stores; `<sector_id>` is hex (`C1`), else `ERR 400 bad-sector-id` (also for `write`) |
| `disk sector write <drive> <track> <side> <sector_id> <hex>` | Write raw hex data to sector; exactly the `size` that `disk sector info` lists |
| `disk sector info <drive> <track> <side>` | List sectors on track: `C=xx H=xx R=xx N=xx size=N` per sector |

## Tape

The cassette deck the Media menu, the F4 key and the pause hub's Eject Tape
button drive. `help tape` on the port shows the same usage.

| Command | Description |
|---------|-------------|
| `tape play` / `tape stop` | Start / stop the deck (F4). PLAY lifts by itself at the end of the tape, at a "stop the tape" block and at a block that cannot be played |
| `tape rewind` | Rewind to the first block |
| `tape eject` | Eject the tape — the pause hub's Eject Tape and the Media menu's Eject Tape, without the confirmation |
| `tape status` | `OK` plus the deck state (motor, playing, position) |
| `tape seek <block>` | Jump to a block of the loaded image. `ERR 409 no-tape` with nothing loaded; `ERR 400 block-out-of-range` |
| `tape volume [0-100]` | Get or set the line-out volume — `OK volume=<n>` |
| `tape lineout on\|off` | Route the deck's audio to the host's playback device (`OK ramping`; `ERR 503 no-playback-device`). An audio device change turns it off |
| `tape linein on [left\|right\|mix]` / `tape linein off` | Record from the host's line/mic input as if from tape (`ERR 503 no-recording-device`). A cassette plays in real time, so `on` answers `ERR 409 speed-not-real-time` while the machine is held to a `system.speed` other than 4, and a change to such a speed stops the recording |


```bash
# List files on drive A
echo "disk ls A" | nc -w 1 localhost 6543

# Extract a file
echo "disk get A GAME.BAS /tmp/game.bas" | nc -w 1 localhost 6543

# Read sector C1 on track 0 side 0
echo "disk sector read A 0 0 C1" | nc -w 1 localhost 6543

# Persist / unmount (File ▸ Save Disk / Eject Disk)
echo "disk status A" | nc -w 1 localhost 6543
echo "disk save A /tmp/out.dsk" | nc -w 1 localhost 6543
echo "disk eject A" | nc -w 1 localhost 6543
```

## Cartridge

The Plus cartridge port. `help cart` on the port shows the same usage.

| Command | Description |
|---------|-------------|
| `cart status` | `OK present=<0 or 1> block=<n> banks=<n> file="<path>"` — `block` is the PicoGX `.xpr` block the cartridge banks index (0-2; always 0 for a `.cpr` or with nothing loaded), `banks` the 16K pages the loaded image was allocated with (32 for a `.cpr` or a one-block `.xpr`, 96 for a larger one, 0 when none; with no machine built, `block`/`banks` read 0); read off the memory device under the same pause lease as `present`/`file`. `present`/`file` are what the host last put in the port; in the quoted `file` field `\"` and `\\` are backslash-escaped and bytes below 0x20, and 0x7F itself, are written as `\xNN`, so the reply stays one line |

```bash
# What cartridge is in the port, and which .xpr block it is on
echo "cart status" | nc -w 1 localhost 6543
```

## Recording

Capture audio and video output. A recording is the machine's own output, so
it is the same on every core: the GUI build with or without an audio device,
`-H`, and the UI-free build. Every frame the machine runs is recorded,
whether or not sound is enabled, the machine is paused between `step frame`s,
or the speed limiter is off.

A start that cannot open or write its file fails with the reason
(`ERR cannot open file: <why>`). A stop whose file could not be written in
full answers `ERR 500 write-failed: <why> (<path>)` instead of `OK`.
The recorder is stopped even when its stop answers `ERR 500`: the file is
left on disk (an AVI is finished as far as it can be, with the frames that
were written), and a second stop answers `ERR not-recording`. After a stop,
`status` answers `OK idle`: the stop's reply is the only report of how the
file ended.

A file that is already at the path stays as it is until the stop. Until then
a session, WAV, YM or AVI recording is in `<name>.recording-<pid>-<n>.<ext>`
beside it, and the stop moves that over the old file. When the recording could
not be written in full, or another file has taken the path since the start, the
file there is kept and the `ERR 500` reply names the other one. That file also remains after a second signal or a crash. (In a
folder that takes no new file, the old file is overwritten from the start.)
A path another recorder is writing is refused. Windows does not refuse it, so
do not give two recorders one path there: the later stop fails or replaces the
other recording.

Every exit that cleans up (IPC `quit`, `-E`/`--exit-after`, a first
SIGTERM/SIGINT, a window close) finishes a recording still running, as a
stop would; a failure is logged. A second signal ends the process at once
and leaves the files as they are.

WAV and AVI files have 32-bit sizes, so a recording ends at 4 GB: the file
stops growing there and is finished complete and playable. Its stop answers
`OK` with ` truncated=size-limit` after the usual fields. Once a file has
stopped growing (that limit, or a write that failed), `status` still says
`recording` until the stop, with ` truncated=size-limit` or ` write-failed`
at the end of its line, and the frame or byte count holds at what the file
has.

### WAV Recording

| Command | Description |
|---------|-------------|
| `record wav start <path>` | Start recording audio to WAV file: the board's samples, every frame |
| `record wav stop` | Stop recording. Returns `OK <path> <bytes>`, `OK <path> <bytes> truncated=size-limit` when the file ended at the size limit |
| `record wav status` | `OK recording <path> <bytes>` (then ` truncated=size-limit` or ` write-failed` once the file has stopped growing) or `OK idle` |

### YM Recording

| Command | Description |
|---------|-------------|
| `record ym start <path>` | Start recording PSG registers to YM chiptune file |
| `record ym stop` | Stop recording. Returns `OK <path> <frames>` |
| `record ym status` | `OK recording <path> <frames>` or `OK idle` |

### AVI Recording

| Command | Description |
|---------|-------------|
| `record avi start <path> [quality]` | Start recording video+audio to AVI (default quality: 85). `ERR AVI recording requires libjpeg ...` in a build without libjpeg A quality outside 1-100 is refused |
| `record avi stop` | Stop recording. Returns `OK <path> <frames>` (the frames in the file), `OK <path> <frames> truncated=size-limit` when the file ended at the size limit |
| `record avi status` | `OK recording <path> frames=N bytes=N` (then ` truncated=size-limit` or ` write-failed` once the file has stopped growing) or `OK idle` |

The AVI is MJPEG at 50 frames a second with the board's PCM audio. Its
picture is the machine's canonical frame, the bytes `hash frame` hashes, each
row shown twice: 768x544 in every build, as `screenshot` saves it. It does
not show what the window adds to that frame (scanlines, the window's size or
the render style). The frame is copied at the end of each machine frame and
compressed and written on a thread of its own; when that thread falls behind
(the speed limiter off), a frame is written as an empty video chunk, which
players show as the previous picture, so the video keeps the audio's length.

```bash
# Record 5 seconds of audio
echo "record wav start /tmp/audio.wav" | nc -w 1 localhost 6543
echo "step frame 250" | nc -w 10 localhost 6543
echo "record wav stop" | nc -w 1 localhost 6543
```

## Pokes

Game cheat system supporting .pok format files.

| Command | Description |
|---------|-------------|
| `poke load <path>` | Load pokes from .pok file. Returns `OK loaded N games`. A value line holds `bank address value original`, or the same without `bank`; the bank is ignored. Two layouts are read. One cheat per `N<title>` line: its value lines start with `M`, the last with `Z`, and a bare `Y` ends the file; each cheat is then a game of its own, with one poke of the same name. Or `N<game>`, then `M<title>` per cheat: its value lines start with `Z`, the last with `Y`. A line that does not parse, or an address or value out of range, fails the whole file |
| `poke list` | List loaded games with their pokes and application status. `[value-required]` marks a poke that lets you choose the value (256 in the file) |
| `poke apply <game_idx> <poke_idx> [value]` | Apply one poke. A `[value-required]` poke needs `value` (0-255), else `ERR 400 value-required` and nothing is written |
| `poke apply <game_idx> all` | Apply all pokes for a game, except those that need a value: the reply counts them (`…, 1 skipped (value-required)`) |
| `poke unapply <game_idx> <poke_idx>` | Restore original values for a poke |
| `poke write <hex_addr> <value>` | Direct single-byte poke (0-255) |

```bash
echo "poke load cheats.pok" | nc -w 1 localhost 6543
echo "poke list" | nc -w 1 localhost 6543
echo "poke apply 0 all" | nc -w 1 localhost 6543
echo "poke apply 0 3 99" | nc -w 1 localhost 6543   # e.g. 99 lives
```

## Configuration Profiles

Save and switch between named config presets.

| Command | Description |
|---------|-------------|
| `profile list` | List profiles. Active profile marked with `*`. |
| `profile current` | Show active profile name |
| `profile load <name>` | Switch to named profile. A setting the profile does not name keeps its current value; the built-in profiles name only `model` and `ram_size`. Soft settings apply under a pause lease; when the profile names a `model` or `ram_size` that is not what the machine was built with (staged values do not count), or the last rebuild failed, rebuilds the machine on the main thread (same idle path as `config apply`), along with whatever else is staged. A profile that names `model` drops a staged `config set model`; a staged `model` or `ram_size` that the profile does not name stays staged when there is no rebuild. A profile that cannot be read changes nothing, and a running machine runs on. `ERR 500 rebuild-failed code=<n>` puts the old settings and the current profile back but leaves no machine: the CPC stays stopped until a `profile load` or `config apply` builds one and `run` starts it. A rebuild refused before it began (`ERR 504 rebuild-not-drained`, `ERR 409 z80-not-idle`, `ERR 503 shutting-down`) puts back the old settings, the current profile and the run state. `ERR 504 rebuild-still-running` keeps the profile's settings and leaves the machine paused; `ERR 409 not-from-event` as an `event` command |
| `profile save <name>` | Save current config as named profile |
| `profile delete <name>` | Remove a profile. For a built-in's name it removes the file saved over it, and the built-in is back; a built-in itself cannot be deleted |

## Configuration

Read and write emulator settings.

| Command | Description |
|---------|-------------|
| `config get crtc_type` | `OK 0`-`3` — current CRTC type |
| `config get crtc_info` | `OK type=N chip=<name> manufacturer=<name>` |
| `config get ram_size` | `OK <kb>` — current RAM in KB . While a `config set ram_size` awaits its rebuild, appends ` pending=<kb>` |
| `config get silicon_disc` | `OK 0\|1` — Silicon Disc enabled |
| `config get kbd_layout` | `OK <file>` — the host keymap in use (`resources/keymaps/*.map`). While a `config set kbd_layout` awaits the next frame, appends ` pending=<file>` |
| `config get kbd_layouts` | `OK` then one `*.map` filename per line — the choices the Settings ▸ Input combo offers |
| `config set kbd_layout <file>` | Switch the host keymap live, the same way the Settings combo does: applied on the main thread on the next frame (`OK (applied on next frame)`). `ERR 400 unknown-kbd-layout` if the file is not one of `config get kbd_layouts`. A switch applied while the Settings dialog is open survives its Cancel |
| `config get fullscreen` | `OK <0\|1>` — whether the main window is fullscreen right now (the inverse of `[video] scr_window`). While a `config set fullscreen` awaits the next frame, appends ` pending=<0\|1>`. `ERR 503 no-window` when there is no main window (headless) |
| `config set fullscreen <0\|1>` | Enter or leave fullscreen the way View ▸ Fullscreen does: applied on the main thread on the next frame (`OK (applied on next frame)`); a no-op when the window is already in that state. `ERR 400 fullscreen must be 0 or 1`; `ERR 503 no-window` when headless |
| `config get window` | `OK w=<px> h=<px> scale=<idx> fullscreen=<0\|1>` — the main window's live size in window units, the `scr_scale` index (0 = Fit) and its fullscreen state, published once per frame. Read it back after a resize, scale change or fullscreen round-trip instead of eyeballing a screenshot. `ERR 503 no-window` when headless |
| `config get file` | `OK <path>` — the configuration file this session loaded (see the lookup order in AGENTS.md ▸ Configuration). `ERR 503 not-ready` before the config is read, and in a session that found no configuration file, until a save makes one |

All three `kbd_layout` commands answer `ERR 503 not-ready` until the host
keymap has been loaded — the IPC server comes up before the configuration
is read, so a client connecting at launch may see it briefly.
| `config set crtc_type <0-3>` | Set CRTC type (0=HD6845S, 1=UM6845R, 2=MC6845, 3=ASIC) of the running machine, until the next reset. The reset fits the type from Settings (`[system] crtc_type`), or the model's own when that is -1 |
| `config set ram_size <kb>` | Stage the RAM size (`OK (apply required)`). The running machine keeps the RAM it was built with, through a plain `reset` too; `config apply` rebuilds it with the new size |
| `config get model` | `OK 0`-`3` — live CPC model (0=464, 1=664, 2=6128, 3=6128+). While a `config set model` is staged but not yet applied, appends ` pending=<n>` |
| `config set model <0-3>` | Stage a model change. Returns `OK (apply required)` — it needs `config apply`, **not** plain `reset`: `reset` only resets the board and will NOT reload the model's ROMs or refit its devices |
| `config apply` | Rebuild the machine with the staged settings. Runs on the main thread (the request is drained once per frame), so it is safe from any connection. `ERR 500 rebuild-failed code=<n>` if the rebuild fails, `ERR 504 rebuild-not-drained` if the main loop never claimed the request, `ERR 504 rebuild-still-running` if a claimed rebuild outlasted the wait; `ERR 409 not-from-event` as an `event` command |
| `config save` | Write the configuration to the loaded config file (the one `config get file` names; use it as the pre-check) via the autosave-on-exit write-back: printer/scr_window/serial come from the captured intent, not the live values. Runs on the main thread (drained once per frame, like `config apply`). Works in `--headless`, where the automatic saves (exit, Recent list) never write. A `config set model` staged but not applied is **not** saved (the live model is); `ram_size`/`m4board` (`OK (apply required)` too) and everything applied are. A session started with `-c <file>` writes that file, and makes it (with its directories) when it does not exist yet, whichever configuration was read, or none; from then on `config get file` names it. On macOS a config read from inside the app bundle (`Contents/Resources`) is saved to the profile path (`$XDG_CONFIG_HOME/koncepcja/koncepcja.cfg`, or `~/.config/koncepcja/koncepcja.cfg`; the first save copies the bundle file there and creates the directories), and from then on `config get file` names that file. On Windows the same holds for a config read from the program's folder, and the profile path is `%APPDATA%\konCePCja\koncepcja.cfg`. Without `-c`, the profile path is also what a session writes that read no config file, or one this user cannot write (`/etc/koncepcja.cfg` of an installed package; the first save copies it, with its relative paths made absolute). The automatic saves do that only for `/etc/koncepcja.cfg` or when no file was read: they leave another read-only file alone until a `config save` or Settings ▸ Save has moved the session to the profile. On Windows a read-only file under `HOME` or `XDG_CONFIG_HOME` stays the target, since the next start reads it before the profile. `OK saved to <path>` names the file written; `ERR 404 no-config-file` when the session read no config file, was not started with `-c` and has no profile path (neither `XDG_CONFIG_HOME` nor `HOME` is set, nor `APPDATA` on Windows); `ERR 403 config-not-writable <path>` when the file it would write (a read-only `-c` file or profile, for example; or, for one that does not exist yet, its directory; for the profile path or a new `-c` file, the nearest directory that exists) is not writable; `ERR 500 config-save-failed <path>` when the write itself failed; `ERR 504 config-save-not-drained` / `ERR 504 config-save-still-running` when the main loop did not run it in time; `ERR 409 not-from-event` as an `event` command |
| `config set silicon_disc <0\|1>` | Enable/disable Silicon Disc |
| `config get stereo_width` / `config get channel_b` | `OK <percent>` — the two sliders of Settings ▸ Audio |
| `config set stereo_width <0-100>` | How far apart the sound chip's channels are: 100 (default) = A left only, C right only; 0 = the same on both sides. Applied at once, over up to 40 ms so that it does not click. `ERR 400 stereo_width must be 0-100` |
| `config set channel_b <40-100>` | How loud channel B is on each side, percent of A and C (default 45, the 10K and 22K resistors of the boards). Applied like `stereo_width`. `ERR 400 channel_b must be 40-100` |

## Status

| Command | Description |
|---------|-------------|
| `status` | Overall emulator status summary. Drive state is read between two frames; `ERR 503 busy` if the machine could not be had |
| `status drives` | Detailed drive state (see fields below) |

`status drives` reports one line per drive:

```
drive=A motor=1 track=12 side=0 present=1 flux=1 tracks=80 sides=1 image=demo.hfe write_protected=0 altered=0
```

| Field | Meaning |
|-------|---------|
| `present` | A disc is in the drive. **Use this, not `tracks`** — a flux disc can report `tracks=0` |
| `flux` | The medium is flux-backed (`.hfe`/`.scp`/`.a2r`), so it can be exported as `.scp`/`.hfe` |
| `tracks` / `sides` | Geometry of the medium; `0` means unknown, not empty |
| `track` / `side` | Live head position |
| `altered` | The medium has been written and differs from the file on disk |

Flux discs carry no sector view, so `tracks` is the flux cylinder count and
`sides` is always 1 — the FDC captures side 0 only.

## ASIC Registers (Plus Range)

| Command | Description |
|---------|-------------|
| `regs asic` | Dump ASIC state: sprites, DMA, palette, interrupts |
| `regs asic dma` | DMA channel details (3 channels) |
| `regs asic sprites` | All 16 hardware sprite positions and magnification |
| `regs asic interrupts` | Raster line, DMA IRQ flags, vector |
| `regs asic palette` | 32-colour ASIC palette in RGB |
| `asic sprite <n>` | Individual sprite info |
| `asic palette [index]` | Read palette entry or all entries |
| `asic dma <channel>` | Individual DMA channel state |

## Silicon Disc

256 KB battery-backed RAM disc in banks 4-7. Its contents are kept between
sessions in `silicon-disc.ksdx` beside the configuration file. `snapshot load`
leaves them as they are; use `sdisc save` and `sdisc load` to go back to an
earlier state.

| Command | Description |
|---------|-------------|
| `sdisc status` | `OK enabled\|disabled allocated\|not-allocated size=256K banks=4-7` |
| `sdisc clear` | Zero all 256 KB of Silicon Disc memory |
| `sdisc save <path>` | Save Silicon Disc contents to file |
| `sdisc load <path>` | Load Silicon Disc contents from file (auto-enables if disabled) |

## ROM Management

Load and unload ROM images in 32 expansion ROM slots.

| Command | Description |
|---------|-------------|
| `rom list` | List all 32 slots with loaded ROM paths |
| `rom load <slot> <path>` | Load ROM file into slot (0-31). Validates ROM header. Pauses the machine first (`ERR 409 z80-not-idle` if the Z80 thread is stuck); the file is read before the pause, the ROM table mutation under it. A ROM shorter than 16K is fitted, zero-filled to its end; `ERR 400 rom-too-big` for a longer one. |
| `rom unload <slot>` | Unload ROM from slot (2-31; system ROMs 0-1 cannot be unloaded). Same pause-lease contract as `rom load`. |
| `rom info <slot>` | `OK slot=N loaded=true\|false size=16384 crc=XXXXXXXX path=...` Same pause-lease contract as `rom load`. |

```bash
echo "rom list" | nc -w 1 localhost 6543
echo "rom load 7 maxam.rom" | nc -w 1 localhost 6543
```

## M4 Board

The M4 Board's SD card is a folder on this computer (`[peripheral]
m4_sd_path`); its HTTP server shows that folder to a browser.

| Command | Description |
|---------|-------------|
| `m4 status` | `OK enabled=0\|1 sd_path=<path>\|(none) dir=<current> files=<open>/<max> cmds=<n>` |
| `m4 ls` | `OK`, then one name per line of the current directory; a folder starts with `>`. Inside a `.dsk`, the files on that disc. `ERR 400 no-sd-path`; `ERR 403 path-traversal`; `ERR 409 z80-not-idle` when the disc image could not be read between two frames; `ERR 500 <reason>` |
| `m4 cd <path>` | Change the current directory, or enter a `.dsk` file as if it were one: `OK <current>`. `/` goes back to the root, `..` leaves a disc image. `ERR 400 no-sd-path`; `ERR 400 cannot-cd-inside-container` (a disc image has no folders); `ERR 403 path-traversal` (outside the SD folder); `ERR 404 not-a-directory`; `ERR 409 z80-not-idle`; `ERR 500 cannot-open-dsk` (the file is not a readable disc image); `ERR 500 <reason>` |
| `m4 reset` | Reset the board. `ERR 400 pause-first` while the machine runs |
| `m4 wifi [0\|1]` | Read (`OK 0\|1`) or set whether CPC programs reach the network |
| `m4 http [status]` | `OK running=0\|1 port=<n> bind=<ip>` |
| `m4 http start` | Start the HTTP server at `m4_http_port`, or the first free one of the nine ports after it: `OK started`, or `OK already-running`. `ERR 500 no-free-port` when it could take none of them |
| `m4 http stop` | `OK stopped` |
| `m4 ports` | `OK count=<n>`, then ` <cpc>:<host>:user\|auto:active\|idle` per port mapping |
| `m4 port set <cpc> <host>` | Map a CPC port to a port of this computer (each 1-65535, else `ERR 400`) |
| `m4 port del <cpc>` | Remove a mapping |

## Plotter

HP 7470A plotter emulation. The `export` path is relative to the emulator's
working directory.

| Command | Description |
|---------|-------------|
| `plotter status` | `OK pen=<n> pen_down=0\|1 x=<x> y=<y> segments=<n> page_overflow=0\|1`. The page holds 16,384 segments. The first segment that does not fit sets `page_overflow=1`. The preview and SVG contain only the stored portion. Use `plotter clear` to start a fresh page and reset the flag. `ERR 409 z80-not-idle` when the machine could not be read between two frames (also for `plotter clear`) |
| `plotter export [path]` | Write the current drawing as SVG (default `plotter_output.svg`). Reply `OK exported to <path>`. Errors: `ERR 403 path-traversal-blocked` (absolute path or `..`); `ERR 500 export-failed cannot-open <reason>` (the file could not be created); `ERR 500 export-failed write-error <reason>` (opened, but a write or the final flush failed, e.g. disk full); `ERR 500 export-failed machine-busy <reason>` (the machine could not be read between two frames; no file is written). The token after `export-failed` is stable; for the first two `<reason>` is the OS's `strerror` text (locale-dependent, for humans) and runs to the end of the line |
| `plotter clear` | Discard all drawn segments. `OK` |
| `plotter` (no or unknown subcommand) | `ERR 400 usage: plotter (status\|export [path]\|clear)` |

## Serial Interface

| Command | Description |
|---------|-------------|
| `serial status` | Report interface/backend configuration and counters. `tx_empty`, `rx_available`, `rx_fifo=0-3` and `rx_overrun` are read off the board's serial card (DART channel A RR0/RR1, what the CPC sees at `&FADD`); `rx_pending=N` counts bytes `serial send` and the Serial Terminal queued that are still waiting for room in that three-byte FIFO. `tx_dropped=N` counts bytes the CPC sent that the backend could not deliver (not connected, peer gone, disk full). `backend_connected=0\|1` is the resolved state; for a TCP backend `backend_status` reads `Connecting to host:port` while the connect is in flight, `Connected to …` once it completes and `Disconnected from …` after a refusal or hang-up |
| `serial send <byte>` | Queue one byte for the CPC to receive. The bridge moves queued bytes into the card's RX FIFO as it has room (at most three per frame, never an overrun). `ERR 409 serial-card-not-on-host-wire` while the card is disabled or the plotter backend owns its wire; `ERR 507 rx-queue-full` past 64 KiB queued |
| `serial send_string <text>` | Queue text for the CPC to receive, like `serial send` |
| `serial config get` | Report serial configuration |
| `serial config set <key> <value>` | Change a serial configuration field |

## Data Areas

Mark memory regions as data (not code) for correct disassembly output.

| Command | Description |
|---------|-------------|
| `data mark <start> <end> <bytes\|words\|text> [label]` | Mark address range as data |
| `data clear <addr\|all>` | Remove data area at addr, or clear all |
| `data list` | List all data areas: `XXXX XXXX type [label]` per line |

```bash
echo "data mark 0x8000 0x80FF bytes sprite_data" | nc -w 1 localhost 6543
echo "data mark 0x9000 0x903F text message_table" | nc -w 1 localhost 6543
echo "data list" | nc -w 1 localhost 6543
```

## Graphics Finder

Decode and manipulate CPC pixel data at arbitrary memory addresses. Both `view`
and `paint` use the RAM the CPU has banked in at `addr`, with any ROM paged over
it ignored: what `mem read --view=ram` shows and `mem write` changes. Width is
1-256 bytes and height 1-256 rows.

| Command | Description |
|---------|-------------|
| `gfx view <addr> <w_bytes> <h> <mode> [path]` | Decode pixels under a pause lease. If path given, export as BMP (path traversal-checked, `ERR 403`). Returns dimensions. |
| `gfx decode <byte_hex> <mode>` | Decode a single byte to palette indices |
| `gfx paint <addr> <w> <h> <mode> <x> <y> <color>` | Set pixel colour at (x,y) in the decoded region |
| `gfx palette` | Show current 16-colour palette as RGBA hex (on a Plus, the ASIC's pens), read under a pause lease |

Mode 0 = 2 pixels/byte (16 colours), Mode 1 = 4 pixels/byte (4 colours), Mode 2 = 8 pixels/byte (2 colours).

```bash
# View 16x16 sprite at 0xC000 in Mode 1, export to BMP
echo "gfx view 0xC000 4 16 1 /tmp/sprite.bmp" | nc -w 1 localhost 6543

# Show palette
echo "gfx palette" | nc -w 1 localhost 6543
```

## Disassembly Export

Export memory as Z80 assembly source.

| Command | Description |
|---------|-------------|
| `disasm export <start> <end> [path] [--symbols]` | Export range as `.asm` source that assembles back to the same bytes. Uses data areas for correct formatting. With `--symbols`, includes symbol labels. If path given, writes to file; otherwise returns in response. |

```bash
echo "disasm export 0x4000 0x5FFF /tmp/game.asm --symbols" | nc -w 1 localhost 6543
```

## Session Recording

Record and replay full emulator sessions (input events + state snapshots).

| Command | Description |
|---------|-------------|
| `session record <path>` | Start recording. The file starts with a snapshot of the machine; no separate snapshot file is written. A file already at the path is kept until the stop (see [Recording](#recording)). `ERR 403 path-traversal-blocked` for a path that leads out through `..` (also for `session play`) |
| `session play <path>` | Start playback. Loads the embedded snapshot first. A fitted Silicon Disc has the contents recorded in it during the replay and gets its own back when the replay ends; what the replay writes to it is dropped. A reset or a `snapshot load` ends the replay. However it ends, every key is released. Returns `OK playing from <path> frames=N`. |
| `session stop` | Stop recording or playback. A recording answers `OK stopped recording (frames=N events=N)`, or `ERR 500 write-failed <reason>` when it has ended but its file is not whole (e.g. the disc is full) |
| `session status` | `OK state=idle\|recording\|playing frames=N events=N path=...` |

```bash
# Record a session
echo "session record /tmp/demo" | nc -w 1 localhost 6543
# ... play for a while ...
echo "session stop" | nc -w 1 localhost 6543

# Play it back
echo "session play /tmp/demo" | nc -w 1 localhost 6543
```

## Enhanced Search

Full-memory search with glob-style wildcards. Searches the entire 64K address space.

| Command | Description |
|---------|-------------|
| `search hex <pattern> [--view=read\|ram]` | Search for hex bytes. `??` = any one byte, `*` = 0 to 256 bytes. Max 256 results. |
| `search text <pattern> [--view=read\|ram]` | Search for ASCII text, in either case. |
| `search asm <pattern>` | Search for Z80 mnemonics with `?` (single char) and `*` (any sequence) glob wildcards. Always CPU view. |

Note: `search` scans 0x0000-0xFFFF. For range-limited search, use `mem find`.

```bash
# Find all RET instructions
echo "search asm ret" | nc -w 1 localhost 6543

# Find all JP instructions with any operand
echo "search asm jp *" | nc -w 1 localhost 6543
```

## CLI Flags

| Flag | Description |
|------|-------------|
| `--headless` / `-H` | Run without window or audio. IPC and screenshots still work. |
| `--exit-after <spec>` / `-E <spec>` | Exit after duration: `100f` (frames), `5s` (seconds), `3000ms` (milliseconds). |
| `--exit-on-break` / `-B` | Exit with code 1 on breakpoint instead of pausing. |

## Error Codes

| Code | Meaning |
|------|---------|
| `400` | Bad arguments or syntax |
| `403` | Not allowed: a path that leads out through `..`, a file that may not be written |
| `404` | Resource not found, or an unknown command (`unknown-command`) |
| `408` | Timeout |
| `409` | Not possible in the state the machine or the server is in (`machine-not-ready`, `z80-not-idle`, `frame-step-busy`, `stopped-elsewhere`, a device that is not fitted, ...) |
| `415` | Unsupported file format |
| `500` | Internal error; a file that could not be written |
| `502` | `--connect` frontends: the core's answer could not be read |
| `503` | Service unavailable (no window, no machine, `shutting-down`) |
| `504` | The main loop did not do the work in time |
| `507` | No room: the serial receive queue is full |

## Typical Automation Workflow

```bash
#!/bin/bash
# Boot CPC, load a DSK, run a program, verify output

./koncepcja --headless &
EMU_PID=$!
sleep 2

# Wait for BASIC prompt
echo "wait vbl 150" | nc -w 10 localhost 6543

# Load disk
echo "load /path/to/game.dsk" | nc -w 2 localhost 6543

# Type RUN"GAME and press RETURN. Only the outer quotes are taken off; the one
# inside needs no backslash
echo 'input type "RUN"GAME~RETURN~"' | nc -w 1 localhost 6543

# Wait for game to load
echo "step frame 500" | nc -w 30 localhost 6543

# Verify screen content
HASH=$(echo "hash frame" | nc -w 1 localhost 6543)
echo "Screen hash: $HASH"

# Take screenshot
echo "screenshot /tmp/game_loaded.png" | nc -w 1 localhost 6543

# Clean up
echo "quit 0" | nc -w 1 localhost 6543
```
