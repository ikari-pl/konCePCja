# PicoGX .xpr test carts

The carts that measured the PicoGX's `.xpr` block switch on a real GX4000
(2026-12-09, PicoGX firmware 1.2.2). `docs/hardware/picogx.md` §6 is the
behaviour they established. The photos of the runs are in
`docs/hardware/picogx-xpr/`.

| File | Banks | md5 |
|---|---|---|
| `xpr_test.xpr` | 96 (1.5 MB) | `6bc8db482181668826a95668da436d4d` |
| `xpr_ctrl.cpr` | 32 (512 KB, the control) | `a1a0ee6cf769419e802e688c65f0a1dc` |
| `xpr_q96.xpr` | 96 | `9199211b78da002dd9adf0f3d775a5bf` |
| `xpr_q64.xpr` | 64 | `ca0caaf47139b2720fdae3a6586cfe94` |
| `xpr_q40.xpr` | 40 | `e0e79d777a13476ca54a953d2dbf85ed` |
| `xpr_q32.xpr` | 32, in the `.xpr` format | `239e459cf577aaa995381d14804bf019` |

`python3 build.py` rebuilds all six from `xpr_test.asm` and `xpr_q.asm`
(sjasmplus on `PATH`, or `SJASMPLUS=...`), byte for byte: the fill is
seeded. Bank k of block b carries the signature `"XPRT" b k (32b+k)
~(32b+k)` at `0x3F00`, so any bank read tells which one it was. Bank 0 of
every block is the test code, and its `0x3FFC`-`0x3FFF` hold `B0+b D0+b C9
F0+b`. Everything runs from RAM, with both ROMs off while drawing. The
border is blue while a test runs and black when it is done.

## xpr_test.xpr and xpr_ctrl.cpr: the switch rules

17 bands, one per test, then three rows of bits (white = 1, most
significant bit first, red separators). Green means the documented
behaviour; red means not.

- A: the boot block is the first, and every bank's signature is right.
- B / C / D: every bank of block 1 / 2 / 3 reads back exactly
  (checksums). Black on the control.
- E: a read of `0x3FFE` selects the 2nd block. F: `0x3FFD`, the 3rd.
  G: `0x3FFF` from the 3rd selects the 1st. H: `0x3FFC` from the 2nd
  changes nothing.
- I / J / K: the same switch with bank 0 mapped at `0x4000` or `0x8000`
  (RMR2), or as the upper ROM (`0xDF 0x80`).
- L / M: a read of bank 1's `0x3FFE` (lower or upper ROM) switches
  nothing. N: a write to `0x3FFE` switches nothing.
- O: the read right after the switch already comes from the new block.
- P (a question, not a verdict): an opcode fetch at `0x3FFE`. White
  means it switches; white and black stripes mean it doesn't.
- Q: the byte of the read that switches comes from the old block.

Measured on the GX4000 + PicoGX (`xpr_test.jpg`, `xpr_ctrl.jpg`):

- xpr_test: A-O green, P white (a fetch switches), Q green. The bit rows
  read R1 `01 02 00 01 01 02 01 00`, R2 `00 00 01 01 C9 D0 F2 B1`, R3
  `00 00 00 00 00 00 A5 5A`.
- xpr_ctrl: A, B and E-O green, C and D black, P stripes, Q green; R1 is
  all `00`. A 512 KB cart never switches.

## xpr_q*.xpr: carts that are not three whole blocks, and the save channel

One program, built for four bank counts. It prints hex lines: an id, then
bytes. A bank's signature shows as 4 bytes: `58` ("X": the signature is
there), then its block, its bank and its global number.

| id | what |
|---|---|
| `00` | the bank count, the boot block, `A5 5A` |
| `01` | bank 0's signature at boot |
| `10 11 17 18 1F` | after a read of `0x3FFE` (2nd block): banks 0, 1, 7, 8, 31 |
| `20 21 27 28 2F` | after `0x3FFD` (3rd block): the same banks |
| `30 31` | from there, after `0x3FFF` (1st block): banks 0 and 1 |
| `40` | q96 only: the block before / after a read of `0x3FFE` in the save channel's write mode / after the stop |
| `41` | q96 only: save bytes 0 and 1 (`42 FE`: the write mode stored both reads), the byte read at `0x3FFE` in read mode, the block then, the block after the stop |
| `50` | q96 only: the block the cart is left in (`02`) |

Measured on the GX4000 + PicoGX, in the order q96, q64, q40, q32, each from
power-off (`xpr_q96.jpg` ... `xpr_q32.jpg`):

- q96: every line as the switch rules predict. Line `40` is `00 00 00` and
  `41` is `42 FE 00 00 00`: in the save channel's write and read modes, a
  read of `0x3FFE` is data and switches nothing.
- q64: lines `20`-`2F` (the 3rd block, not in the file) show q96's 3rd
  block, loaded one run earlier. A switch to a block the file lacks
  happens, and its banks serve what an earlier cart left in the PicoGX,
  even after a power cycle. Lines `30 31` are back in the 1st block.
- q40: lines `10 11 17` are as expected. Lines `18` and `1F` (banks the
  file lacks) and `2x` show the earlier carts' banks.
- q32: no line ever leaves block 0. An `.xpr` of 32 banks never switches.

`test/cartridge.cpp` loads all six files and checks each bank's signature
and each block's last four bytes, so a rebuilt cart must keep both.

konCePCja runs every cart the same way on the fast and the faithful tier.
The one difference: the banks a file lacks read `00 00 00 00` (there is no
earlier cart to serve, `picogx.md` §6). Run q96 with `-O system.picogx=1` so
the save channel answers.
