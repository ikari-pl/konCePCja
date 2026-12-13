# sprram_readback

## What it shows and what passes

Does the ASIC's sprite RAM (`&4000-&4FFF`, the register page in) give back
what was written?  The cart writes all 4 KB with junk in each byte's upper
nibble (the pixel is the low 4 bits), then shows four bands and three rows
of bits (white = 1, black = 0, MSB first, red separators):

| Band | Test | Green |
|---|---|---|
| A | read back, the sprites hidden (magnification 0) | every low nibble as written |
| B | the upper nibble of every read | it reads 0 (red: something else) |
| C | 32 more passes with all 16 sprites on screen | no error |
| D | `ldir` of sprite 0 onto sprite 1, read back | sprite 1 = sprite 0's pixels |

E1 is the first 8 bytes read back, E2 the 8 bytes written there, E3 the
error counts and the first error.  The border is blue while it runs (~5 s),
black when done; the 16 sprites show the pattern along the bottom.

GX4000 (photographed 2026-12-08): **A, B, C, D all green**; E1 =
`00 01 02 03 04 05 06 07` for E2 = `C0 D1 E2 F3 04 15 26 37`; E3 all zero.
The console keeps 4 bits a pixel and reads the upper nibble as 0.

Before this change the emulator showed B red (E1 = E2): it returned the
whole byte written.

## Build

    sjasmplus --raw=sprram_readback.bin sprram_readback.asm

`sprram_readback.cpr` is `sprram_readback.bin` padded to 16 KB as a single
cartridge block (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
