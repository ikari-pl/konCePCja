# raster_phase

## What it shows and what passes

Where a palette write made by a raster interrupt handler lands.  Ten bands of
20 lines; in each, every third line (2, 5, 8 ... from the band's first) raises
the raster interrupt, whose handler turns pen 0 red and blue in turn.  Grey
ticks mark every character (1 us), wide ones every tenth.  `US` is the end of
the handler's `LD (&6400),HL`, in us from the interrupt; CRTC R0 = 63, R2 = 46.

![the console](raster_phase_gx4000.jpg)

Edges in characters from the start of the programmed line, the six interrupts
of each band (128 = the write is hidden in the border):

| Band | Program under it | US | GX4000 (photographed 2026-12-12) | Emulator now |
|---|---|---|---|---|
| 1 | HALT | 80 | 131 131 131 131 131 131 | 130.5 x 6 |
| 2 | NOP | 80 | 131 131 131 131 131 131 | 130.5 x 6 |
| 3 | EX (SP),HL | 80 | 135 134 136 135 134 133 | 135.5 135.5 132.5 132.5 132.5 132.5 |
| 4 | PUSH HL | 80 | 132 132 134 132 132 134 | 131.5 131.5 133.5 131.5 131.5 133.5 |
| 5 | HALT | 46 | 97 97 97 97 97 97 | 96.5 x 6 |
| 6 | PUSH HL | 43 | 97 94 97 94 97 96 | 96.5 93.5 96.5 93.5 96.5 95.5 |
| 7 | PUSH HL | 46 | 99 99 97 97 99 97 | 98.5 98.5 96.5 96.5 98.5 96.5 |
| 8 | PUSH HL | 47 | 101 98 101 98 101 98 | 100.5 97.5 100.5 97.5 100.5 97.5 |
| 9 | PUSH HL | 55 | hidden | hidden |
| 10 | PUSH HL | 64 | hidden | hidden |

Before the raster interrupt moved to the line's HSYNC, the emulator had every
edge 47 characters earlier: bands 5-9 showed whole lines and band 10 a step.

Left over: the console's edges are half a character later throughout, and
band 3 differs by up to 3 characters.

## Build

    sjasmplus --raw=raster_phase.bin raster_phase.asm

`raster_phase.cpr` is `raster_phase.bin` padded to 16 KB as a single cartridge
block.  (On the console the same program ran from a larger cartridge.)

Contributed under the inbound license grant in CONTRIBUTING.md.
