# PicoGX cartridge save channel — Device spec

Source: the cartridge author's programming notes,
https://github.com/Neo2003/PicoGX/blob/master/Programming.md (summarised).
Where they are silent, the behaviour was measured on a real PicoGX in a
GX4000 (marked HARDWARE) or chosen here (marked MODEL).

## 1. What the cartridge sees

A cartridge has no write line: it sees only reads, as (bank, 14-bit
offset). It cannot tell through which CPU window (RMR2 low slot or the
upper-ROM window) a read arrives — the model therefore keys on the
BANK, never the CPU address. Only real CPU reads count; debugger and IPC
peeks (`mem_peek_cpu`, copy views) never touch the channel.

## 2. Commands

Three consecutive bank-0 reads at offsets `#133C`, `#25C4`, then `N`
(any other cartridge read in between — a code fetch included — breaks
the sequence; RAM reads do not) issue command `N` (its offset's low
byte):

| N | Effect |
|---|---|
| 5 | read mode: bank-0 reads return the save (random access, offset = save offset) |
| 6 | write mode: every bank-0 read stores its offset's low byte into the save, sequentially from offset 0 |
| 7 | stop: normal bank 0 again; if a write was open, the save is committed |

HARDWARE: in write mode a command sequence's own reads are NOT stored -
a save written as 256 bytes of data then stop ends at the data on the SD
card (byte for byte; the rest of the 16 KB untouched).  The model holds a
possible sequence's first reads and stores them only if the sequence
breaks (another bank-0 read, or a read of another bank).

HARDWARE: after the stop that commits a write the device is busy writing
its SD card: a read command issued straight after it is ignored (bank 0
keeps serving the ROM).  Returning to the ROM after any stop is immediate.
MODEL: commands are ignored and the ROM served for `system.picogx_busy_ms`
after a commit (default 100 ms, counted in 20 ms frames).  The real
duration was not measured - software should poll for read mode (bank 0
no longer showing the ROM) and retry rather than assume a delay.

## 3. Storage (host)

16 KB per cartridge: `<cart dir>/saves/<cart name>.SAV`, loaded when the
cartridge is plugged, written after each commit (the bridge's per-frame
sync, `sync_picogx`). A missing file reads as 16 KB of `0x00` (HARDWARE: a
PicoGX with no save for the cartridge reads back zeros).  A cartridge
loaded from a .zip is named after its entry (`<zip dir>/saves/<entry
name>.SAV`), so each cartridge in one archive keeps its own save.

The write goes to `<save>.<pid>.tmp` and is renamed over the .SAV, so a
crash or a full disk leaves the previous save whole.  A failed write is
logged once and retried about once a second (50 frames), or at once on the
next commit; a cartridge swap, a rebuild, a stop or an exit (any exit that
writes back dirty discs: IPC `quit`, `-E`, SIGTERM, a window close) tries
once more before the buffer goes, and logs `SAVE LOST` naming the file if
that fails too.  A .SAV that is not a regular file (a symlink, a directory)
is not loaded, and the rename replaces a symlink rather than writing through
it.  When `<cart
dir>/saves` cannot be written the save goes to `saves/<name>-<hash>.SAV` in
the user's preferences directory, the hash (FNV-1a of the cartridge's
canonical path, symlinks resolved, and archive entry) keeping same-named
cartridges apart.  A write that reaches `<cart dir>/saves` removes the
preferences copy, so a preferences copy that exists holds the last save: it
is loaded whenever it is there (no file times are compared - the two files
may sit on filesystems with different clocks or timestamp precision).  The
tier benchmark puts the save back after each of its runs, like the rest of
the machine.

Enable with `[system] picogx=1` (or `-O system.picogx=1`); off by default.
`[system] picogx_busy_ms` (default 100) sets the busy time after a commit
(at most 65535 frames).

## 4. State

`mem_state` v2 tail: the FSM (`pgx_seq`, `pgx_mode`, `pgx_wpos`, the
per-access latch) and a commit counter; v3 adds the busy count.  The 16 KB
buffer is host-owned wiring (zeroed in the blob, like the cartridge
image).  v1 and v2 memory blobs still load: a v1 blob starts the PicoGX
idle; a v2 blob carries its recogniser and starts not busy.

MODEL: a machine reset (F5, an SNA load) is a power-on for the cartridge:
normal mode, no half-seen sequence, not busy - bank 0 serves the ROM.  The
save buffer and the commit counter are the host's and survive it.

## 5. Test

A cartridge that runs from RAM: wait 3 s after power-on, read the save,
stop, write 256 pad bytes and an 8-byte pattern, stop (the commit), read
again, stop, and show how long each switch took and the bytes read.  On a
real PicoGX (three power-ups): read mode and the ROM switch at once; the
first power-up reads zeros, later ones the pattern (the commit survives a
power-off); the read straight after the commit is refused.  The model
gives the same results, and the same .SAV byte for byte, on the fast and
the faithful tier.
