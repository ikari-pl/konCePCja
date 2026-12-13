# ink_test

Console photo: `B_hw27_raster_int_ink_step`, as named in the table on #170.

## What it shows and what passes

Rows of blue/green stripes. A raster INT at line 100 writes pen 3 to red.

Console: the red starts at the left edge on a whole line (line 101), with no mid-line step.

## Build

    sjasmplus --raw=ink_test.bin ink_test.asm

`ink_test.cpr` is `ink_test.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
