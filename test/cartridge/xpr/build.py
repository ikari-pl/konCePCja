"""Build the PicoGX .xpr test carts (README.md here) from xpr_test.asm and
xpr_q.asm.  Needs sjasmplus (on PATH, or SJASMPLUS=/path/to/sjasmplus).

  python3 build.py [OUTDIR]        (default: this directory)

-> xpr_test.xpr   96 banks (1.5 MB): the block switch rules
   xpr_ctrl.cpr   32 banks (512 KB): the control - nothing may switch
   xpr_q96.xpr    96 banks: the reference for xpr_q, and the save channel
   xpr_q64.xpr    64 banks: two blocks, the third switched to
   xpr_q40.xpr    40 banks: the second block holds banks 0-7 only
   xpr_q32.xpr    32 banks in the .xpr format: one block

Bank k of block b (g = 32b + k) holds "XPRT" b k g ~g at 0x3F00.  Banks
1-31 of a block are a pseudo-random fill (seeded, so every build is byte
for byte the same - see the md5 sums in README.md); bank 0 of every block
is the test code, padded with 0xFF, with 0x3FFC-0x3FFF = B0+b D0+b C9 F0+b.
"""
from __future__ import annotations

import os
import random
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BANK = 0x4000
SIG = 0x3F00


def pack_cpr(banks: list[bytes]) -> bytes:
    """RIFF "AMS!", one "cbNN" chunk of 16 KB per bank (at most 32)."""
    assert len(banks) <= 32
    body = bytearray(b"AMS!")
    for n, data in enumerate(banks):
        body += b"cb%02d" % n + struct.pack("<I", BANK) + data
    return b"RIFF" + struct.pack("<I", len(body)) + bytes(body)


def pack_xpr(banks: list[bytes]) -> bytes:
    """RIFF "CXME", "NBBK" 00 20, then "CX" <hi> <lo> 16 KB per bank
    (RASM's BUILDCPR EXTENDED layout, as PicoGX firmware 1.2.2 loads)."""
    assert 1 <= len(banks) <= 96
    body = bytearray(b"CXME")
    body += b"NBBK" + struct.pack("<I", 2) + b"\x00\x20"
    for i, data in enumerate(banks):
        body += b"CX" + bytes([i >> 8, i & 0xFF]) + struct.pack("<I", BANK)
        body += data
    return b"RIFF" + struct.pack("<I", len(body)) + bytes(body)


def sig(b: int, k: int) -> bytes:
    g = 32 * b + k
    return b"XPRT" + bytes([b, k, g, ~g & 0xFF])


def fill(b: int, k: int) -> bytes:
    d = bytearray(random.Random(0x5852_0000 + 32 * b + k).randbytes(BANK))
    d[SIG:SIG + 8] = sig(b, k)
    return bytes(d)


def bank0(code: bytes, b: int) -> bytes:
    assert len(code) <= SIG, f"the code is {len(code):#x} bytes"
    d = bytearray(code + b"\xff" * (BANK - len(code)))
    d[SIG:SIG + 8] = sig(b, 0)
    d[0x3FFC:0x4000] = bytes([0xB0 + b, 0xD0 + b, 0xC9, 0xF0 + b])
    return bytes(d)


def assemble(src: str, define: str, work: Path) -> bytes:
    asm = os.environ.get("SJASMPLUS") or shutil.which("sjasmplus")
    if not asm:
        raise SystemExit("sjasmplus not found (PATH or SJASMPLUS=...)")
    raw = work / "code.bin"
    r = subprocess.run([asm, "--nologo", f"-D{define}", f"--inc={work}",
                        f"--raw={raw}", str(HERE / src)],
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(r.stdout + r.stderr)
    return raw.read_bytes()


def main(argv: list[str]) -> int:
    out = Path(argv[1]) if len(argv) > 1 else HERE
    work = out / "build"
    work.mkdir(parents=True, exist_ok=True)
    # xpr_test: SMALL=0 (three blocks, .xpr) and SMALL=1 (the .cpr control).
    # The code carries every bank's 16-bit sum (xpr_sums.bin) to check it.
    for small, nblk in ((0, 3), (1, 1)):
        banks = {(b, k): fill(b, k) for b in range(nblk) for k in range(1, 32)}
        sums = bytearray()
        for b in range(nblk):
            for k in range(32):
                s = sum(banks[b, k]) & 0xFFFF if k else 0
                sums += struct.pack("<H", s)
        (work / "xpr_sums.bin").write_bytes(bytes(sums))
        code = assemble("xpr_test.asm", f"SMALL={small}", work)
        image = []
        for b in range(nblk):
            image.append(bank0(code, b))
            image += [banks[b, k] for k in range(1, 32)]
        name = "xpr_ctrl.cpr" if small else "xpr_test.xpr"
        pack = pack_cpr if small else pack_xpr
        (out / name).write_bytes(pack(image))
        print(f"{name}: {len(image)} banks")
    # xpr_q: one program, four bank counts.
    for cart in (96, 64, 40, 32):
        code = assemble("xpr_q.asm", f"CART={cart}", work)
        image = [bank0(code, g // 32) if g % 32 == 0 else fill(g // 32, g % 32)
                 for g in range(cart)]
        (out / f"xpr_q{cart}.xpr").write_bytes(pack_xpr(image))
        print(f"xpr_q{cart}.xpr: {cart} banks")
    shutil.rmtree(work)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
