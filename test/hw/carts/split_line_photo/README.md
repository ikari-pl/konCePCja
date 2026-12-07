# split_line_photo

Console photo: `B_hw26_split_line`, as named in the table on #170.

## What it shows and what passes

Every char row's first line is white on blue. A Plus split at line 96 (row 12's white line) switches to an all-red block.

Console: a thin white line sits directly on top of the red. The split takes effect on the line after the programmed one.

## Build

    sjasmplus --raw=split_line_photo.bin split_line_photo.asm

`split_line_photo.cpr` is `split_line_photo.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
