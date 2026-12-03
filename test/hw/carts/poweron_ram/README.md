# poweron_ram

Console photo: `D_poweron_ram_1..3`, as named in the table on #170.

## What it shows and what passes

One square per 256-byte page (base 0x4000-0xFFFF, then banks 4-7): blue = all 0x00, white = all 0xFF, green = only 00/FF, red = anything else. Below that, four rows of bits: the first 8 bytes at 0x8000, 0xC000, 0x4000 and bank 4's 0x4000.

Console: most pages red, and the zero areas differ per power-up.

Machine-readable: flags at 0x8000 + page index (bit 0 saw 0x00, bit 1 saw 0xFF, bit 2 saw another value), raw bytes kept (see the source header).

## Build

    sjasmplus --raw=poweron_ram.bin poweron_ram.asm

`poweron_ram.cpr` is `poweron_ram.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
