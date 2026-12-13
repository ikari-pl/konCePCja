# hscroll_test

Console photo: `B_hw28_hscroll`, as named in the table on #170.

## What it shows and what passes

Bands at h-scroll 0 / 4 / 8 / 15 / 8 + extend border.

Console: in bands 2-4 the strip the scroll uncovers is BLUE, the character fetched before the display. It is not pen 0. With extend border, the left green strip is hidden and the right edge lines up with the bands above.

## Build

    sjasmplus --raw=hscroll_test.bin hscroll_test.asm

`hscroll_test.cpr` is `hscroll_test.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
