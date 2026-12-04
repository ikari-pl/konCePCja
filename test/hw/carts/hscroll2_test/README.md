# hscroll2_test

Console photo: `B_hw29_hscroll2`, as named in the table on #170.

## What it shows and what passes

As hscroll_test, plus bytes 46-47 of every row are white (what the CRTC fetches at HCC 63). Bands at scroll 0 / 14 / 15 / 8 / 4.

Console: the uncovered strip is WHITE, and scroll 15 is 15 px (band 3's green is one pixel right of band 2's).

## Build

    sjasmplus --raw=hscroll2_test.bin hscroll2_test.asm

`hscroll2_test.cpr` is `hscroll2_test.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
