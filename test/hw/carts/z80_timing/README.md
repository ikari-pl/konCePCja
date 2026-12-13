# z80_timing

Console photo: `B_hw35_palette_pixel`, as named in the table on #170.

## What it shows and what passes

Ten bands of red/green stripes, toggled by OUTs, over a grey 1 us ruler.

Console: the colour changes inside characters, at the pixel of the write (stepped edges and a phase seam), not on character boundaries.

## Build

    sjasmplus --raw=z80_timing.bin z80_timing.asm

`z80_timing.cpr` is `z80_timing.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
