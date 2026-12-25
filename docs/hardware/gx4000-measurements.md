# GX4000 measurements cited in the code

Some rules of the Plus model were settled by running a test cartridge on a real
GX4000 and photographing or filming the screen. Code comments cite those runs by an
id, HW-nn. The ids come from **zakcpc**, a private Amstrad Plus project of the
contributor who made the measurements; its cartridges, notes and photos are not in
this repository. This page keeps what each cited run showed, as recorded in the
commits and comments that use it.

**AceDL** is another Amstrad emulator with Plus support. Where a comment says it
agrees, the same cartridge gave the same result there. That is a second opinion, not
a measurement.

| Id | What was looked at | Result |
|---|---|---|
| HW-26 | Where a split written to `&6801-&6803` takes effect | On the line after the split line; writing the registers again further down splits again |
| HW-28 | The extend-border bit (`&6804` bit 7) | The first character shows the border; the display window does not move and its pixels still feed the scroll |
| HW-29 | What horizontal soft scroll uncovers at the left edge | The character fetched just before the display, not pen 0 |
| HW-31b rev 2 | A PicoGX save made on a GX4000, and a command sent straight after the one that ends it | The save ends at the data, without the stop command's own reads; the PicoGX does not take the following command and keeps serving the ROM. For how long is not measured |
| HW-32 | How long a DMA `PAUSE` lasts | `LOAD` + `PAUSE 37` + `INT` repeats every 39 lines: the line the pause runs out on fetches the next instruction |
| HW-34 | The keyboard read through PSG register 14 while a DMA list writes the PSG on every line | No bad value: the CPU's register selection survives the DMA |
| HW-35 | Where in a line a palette write shows | In the character on screen at the time of the write, from the matching pixel on |
| HW-58 | Sprite pixel memory read back (`test/hw/carts/sprram_readback`) | The low 4 bits as written, 0 above them |

Other runs whose cartridges are here have their own pages: `test/hw/carts/*/README.md`
and `picogx.md` section 6.
