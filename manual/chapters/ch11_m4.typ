#import "../template.typ": *
#set-chapter("M4 Board")

= M4 Board and Virtual Filesystem

#intro[
  The M4 Board is a popular real-world expansion that gives the CPC a network
  connection and SD-card storage. konCePCja emulates it, backing the virtual SD
  card with a directory on your host and serving the same web file manager the
  real board provides.
]

== Overview

#idx("M4 Board")The emulated M4 Board exposes a host directory to the CPC as a
storage device through a command/response protocol. CPC software builds a command
by writing its bytes one at a time to #port[\&FE00], then writes #port[\&FC00] to
execute it; the board places its reply in a ROM overlay at #port[\&E800] for the
CPC to read back. A path-traversal guard keeps CPC software confined to the host
directory it is given. The board is compatible with the `cpcxfer` tool and the M4
Board Android app.

== The web file manager

#idx("M4 HTTP")An embedded HTTP server provides a browser-based file manager for
the virtual SD card. By default it listens on #port[port 8080]:

```
http://localhost:8080/          # web file browser
http://localhost:8080/status    # JSON status
```

From the browser you can list directories, upload and delete files, create
folders, and remotely run a file on the CPC. The endpoints mirror the real M4
Board's `config.cgi` interface, so existing M4 tooling works unchanged:

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey,
  inset: 5pt,
  [*Request*], [*Action*],
  [`GET /`], [The file-browser web page],
  [`GET /config.cgi?ls=<path>`], [List a directory],
  [`GET /config.cgi?cd=<path>`], [Change the CPC's current directory, as `|CD` does; an error if there is no such directory],
  [`GET /config.cgi?run2=<path>`], [Run a file on the CPC],
  [`GET /config.cgi?rm=<path>`], [Delete a file],
  [`GET /config.cgi?mkdir=<path>`], [Create a directory],
  [`GET /sd/<path>`], [Download a file from the virtual SD card],
  [`GET /status`], [Status as JSON],
  [`POST /`], [Upload a file (multipart form)],
  [`POST /reset` / `POST /pause`], [Reset or pause the CPC (deferred to the main thread)],
)

An upload can be up to 64 MB. One that is larger, or that is cut off on the way,
is refused with an error and leaves any file of that name as it was.

Requests made by the pages of other web sites are refused, so a site you visit
cannot read or change the SD folder. The server knows it is being addressed when
the URL holds an IP address, `localhost`, a name without a dot, or a name ending
in `.local`, `.localhost`, `.lan`, `.internal` or `.home.arpa`. Under any other
name it answers `403 Forbidden`; use the IP address instead. In a browser that
opens the server by an address other than `localhost` or `127.0.0.1`, start from
the page at `/`: a file or command address typed straight into the address bar
may be refused.

== Controlling it over IPC

#idx("m4 http")The HTTP server and its port mappings are managed through IPC
(Chapter 9):

```
m4 http status        # is the server running?
m4 http start / stop  # start or stop it (an error if no port is free)
m4 ports              # list CPC-to-host port mappings
m4 port set 80 8080   # map CPC port 80 to host port 8080
```

Operations that change the CPC's state (such as a reset triggered from the web
interface) are deferred to the emulator's main thread, so the board is safe to
drive from a browser while emulation runs.

== Check the SD card directory

Create an empty folder called `card` with a subfolder called `games`.
Use a dedicated folder because changes to the card affect real files
there. Replace the sample path below with the full path on your computer.

```
koncepcja -O peripheral.m4board=1 -O peripheral.m4_sd_path=/tmp/card
```

Send `m4 status` over IPC. Check for `enabled=1` and the expected
`sd_path`. If the directory is wrong, correct the path before copying
files. Now try the following commands.

```
m4 cd /
m4 ls
m4 cd games
m4 status
m4 cd /
```

The listing marks the folder as `>games`. Check for `dir=/games/` in
the status reply. The final command brings you back to the card root.
This test works with the web file manager stopped. If the listing is
right but the browser cannot connect, check `m4 http status` for the
actual address and port.

== Configuration

#idx("m4 config")The board is configured in the #cfg-key[\[peripheral\]] section:

```ini
[peripheral]
m4board=1                  ; enable the board (off by default)
m4_http_port=8080          ; HTTP server port
m4_bind_ip=127.0.0.1       ; bind address (127.0.0.2 works without root on macOS)
m4_port_map_0=80:8080:1    ; cpc_port:host_port:user_override
m4_allow_loopback=0        ; 1 = CPC programs may reach this computer itself
```

The server takes the first free port from `m4_http_port` up to nine above it.
`m4_bind_ip` is an IPv4 address (`localhost` works too); anything else, or an
address this computer does not have, is replaced by `127.0.0.1`.

CPC programs can connect to other machines on your network and on the internet,
and `|HTTPGET` and `|HTTPMEM` can download from them. The computer konCePCja
runs on is left out: a program on the CPC could otherwise use services there
that trust local connections. Set #cfg-key[m4_allow_loopback] to 1 if you want
to reach a server of your own at `127.0.0.1` or `localhost`.

#note[
  While the board is enabled its ROM owns the disc jumpblock, so `CAT` and
  `RUN"` address the SD card (the listing is headed `Drive C:/`) --- even with
  a disk in drive A. To use the floppy again type `|DISC`, AMSDOS's own
  command, which re-installs its vectors, exactly as on real hardware. `|A`
  alone only changes the drive letter and is not enough.
]

`|DIR` and `|ERA` take patterns, as in `|DIR,"games/*.dsk"` or `|ERA,"*.bak"`.
Upper and lower case do not matter in names. While a download runs the CPC
program waits for it, but konCePCja does not: a reset (F5) gives it up.

`|M4ROMOFF` takes the board's ROM out and resets the CPC. It comes back when you
change a machine setting or start konCePCja again.
