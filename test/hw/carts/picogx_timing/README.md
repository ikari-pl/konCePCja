# picogx_timing

Console photo: `C_picogx_timing_run1..3`, as named in the table on #170.

## What it shows and what passes

Rev 2, runs wholly from RAM with both ROMs off. Rows of measured poll counts and read-back bytes.

The byte-for-byte check is the save file: `picogx_timing2.sav` here is what the real PicoGX wrote (16 KB: 0x100 bytes of 0xEE, then the pattern, then nothing; the command sequence's own reads are not stored). Delete any earlier `picogx_timing*.SAV` from the card before a run.

## Build

    sjasmplus --raw=picogx_timing.bin picogx_timing.asm

`picogx_timing.cpr` is `picogx_timing.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
