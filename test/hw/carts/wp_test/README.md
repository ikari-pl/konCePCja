# wp_test

## What it shows and what passes

Emulator-side only: no console photo, because this is debugger behaviour (#168). Six store forms each write 0x9000 once, after a marker write of the case number to 0x9100.

Pass: a write watch on 0x9000 (`wp add 0x9000 1 w`) stops once per case, with the write already in memory and PC past the store; 0x9100 tells which case stopped.

## Build

    sjasmplus --raw=wp_test.bin wp_test.asm

`wp_test.cpr` is `wp_test.bin` padded to 16 KB and repeated in all 32 cartridge blocks (the build that ran on the console).

Contributed under the inbound license grant in CONTRIBUTING.md.
