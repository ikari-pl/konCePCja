# dma_step_photo

Console photo: `A_hw32_dma_step`, as named in the table on #170.

## What it shows and what passes

White ruler line every 8 lines on blue. A raster INT at line 10 starts DMA 0 on [LOAD PSG R8, PAUSE 37, INT] x4. Each DMA INT flips pen 3 blue/red, so each band's height is one step.

Console: bands of 50, 39, 39, 40 lines (the first band includes the start offset).

## Build

    sjasmplus --raw=dma_step_photo.bin dma_step_photo.asm

`dma_step_photo.cpr` is `dma_step_photo.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
