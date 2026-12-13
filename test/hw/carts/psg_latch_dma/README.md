# psg_latch_dma

Console photo: `A_hw34_psg_under_dma`, as named in the table on #170.

## What it shows and what passes

DMA 0 LOADs PSG R8 on every line. The CPU keeps reading R14 (keyboard row 0, nothing pressed).

Pass: the whole screen stays GREEN for at least 10 s. RED, with a white bar growing at the top, means bad reads were seen.

## Build

    sjasmplus --raw=psg_latch_dma.bin psg_latch_dma.asm

`psg_latch_dma.cpr` is `psg_latch_dma.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
