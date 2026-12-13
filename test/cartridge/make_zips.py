#!/usr/bin/env python3
"""Rebuild cpr_and_xpr.zip and xpr_only.zip, byte for byte.

Each member is a one-page cartridge for a 6128+ with the PicoGX on. Its bank
0 copies a stub to RAM and runs it; the stub puts the save channel in write
mode, stores three bytes, stops (the commit) and spins. The three bytes name
the member, so a test that boots the zip sees which one was loaded:

    a.cpr     11 22 33      b.xpr     44 55 66      only.xpr  77 88 99

test/picogx_bridge_test.cpp (ACartridgeInAZipSavesUnderItsOwnName) and
test/slothandler.cpp (slotArchiveEntryCountsEveryCartridgeMember) read them.
"""
import struct
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PAGE = 0x4000


def bank0(data: bytes) -> bytes:
    stub = bytes([0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x06, 0x00])  # write
    for b in data:
        stub += bytes([0x3A, b, 0x00])  # LD A,(00bb): the byte stored
    stub += bytes([0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x07, 0x00])  # stop
    stub += bytes([0x18, 0xFE])  # JR $
    boot = bytes([0xF3, 0x31, 0x00, 0xC0,  # DI ; LD SP,&C000
                  0x21, 0x00, 0x01,        # LD HL,&0100
                  0x11, 0x00, 0x80,        # LD DE,&8000
                  0x01, len(stub), 0x00,   # LD BC,len
                  0xED, 0xB0,              # LDIR
                  0xC3, 0x00, 0x80])       # JP &8000
    page = bytearray(PAGE)
    page[0:len(boot)] = boot
    page[0x100:0x100 + len(stub)] = stub
    return bytes(page)


def riff(form: bytes, chunks: bytes) -> bytes:
    body = form + chunks
    return b"RIFF" + struct.pack("<I", len(body)) + body


def cpr(data: bytes) -> bytes:
    return riff(b"AMS!", b"cb00" + struct.pack("<I", PAGE) + bank0(data))


def xpr(data: bytes) -> bytes:
    nbbk = b"NBBK" + struct.pack("<I", 2) + b"\x00\x20"
    return riff(b"CXME",
                nbbk + b"CX\x00\x00" + struct.pack("<I", PAGE) + bank0(data))


def write(name: str, members: list[tuple[str, bytes]]) -> None:
    with zipfile.ZipFile(HERE / name, "w", zipfile.ZIP_DEFLATED) as z:
        for member, content in members:
            info = zipfile.ZipInfo(member, (2026, 12, 11, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, content)


write("cpr_and_xpr.zip", [("a.cpr", cpr(b"\x11\x22\x33")),
                          ("b.xpr", xpr(b"\x44\x55\x66"))])
write("xpr_only.zip", [("only.xpr", xpr(b"\x77\x88\x99"))])
