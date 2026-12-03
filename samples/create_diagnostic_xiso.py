#!/usr/bin/env python3
"""Create a tiny synthetic XDVDFS/XISO image for OGX Mobile parser diagnostics.

This image is NOT a commercial Xbox game and is NOT gameplay. Its default.xbe
contains only `MOV EAX, 0x4F4758; HLT` so the Stage 4C import/mount/XBE
bootstrap flow can be smoke-tested without copyrighted game data.
"""
from __future__ import annotations

import struct
from pathlib import Path

SECTOR = 2048
IMAGE_BYTES = 0x100000
BASE = 0x00010000
ENTRY_XOR_RETAIL = 0xA8FC57AB
THUNK_XOR_RETAIL = 0x5B6D40B6
ROOT_SECTOR = 0x108
XBE_SECTOR = 0x109
MAGIC = b"MICROSOFT*XBOX*MEDIA"


def put32(buf: bytearray, offset: int, value: int) -> None:
    struct.pack_into("<I", buf, offset, value & 0xFFFFFFFF)


def make_xbe() -> bytes:
    file = bytearray(0x640)
    file[0:4] = b"XBEH"
    put32(file, 0x104, BASE)
    put32(file, 0x108, 0x500)       # SizeOfHeaders
    put32(file, 0x10C, 0x3000)      # SizeOfImage
    put32(file, 0x110, 0x178)       # SizeOfImageHeader
    put32(file, 0x118, BASE + 0x300)
    put32(file, 0x11C, 2)
    put32(file, 0x120, BASE + 0x200)
    put32(file, 0x128, (BASE + 0x1010) ^ ENTRY_XOR_RETAIL)
    put32(file, 0x130, 0x10000)
    put32(file, 0x158, (BASE + 0x2040) ^ THUNK_XOR_RETAIL)

    # .text: executable/readable, file bytes begin at 0x500.
    put32(file, 0x200, 0x06)
    put32(file, 0x204, BASE + 0x1000)
    put32(file, 0x208, 0x100)
    put32(file, 0x20C, 0x500)
    put32(file, 0x210, 0x100)
    put32(file, 0x214, BASE + 0x2A0)

    # .data: writable, zero-filled tail contains an empty thunk list.
    put32(file, 0x238, 0x01)
    put32(file, 0x23C, BASE + 0x2000)
    put32(file, 0x240, 0x200)
    put32(file, 0x244, 0x600)
    put32(file, 0x248, 0x40)
    put32(file, 0x24C, BASE + 0x2A8)
    file[0x2A0:0x2A6] = b".text\0"
    file[0x2A8:0x2AE] = b".data\0"

    put32(file, 0x300, 0x1D0)        # XBE certificate size
    put32(file, 0x308, 0x4F475843)   # Diagnostic title ID: OGXC
    title = "OGX DIAGNOSTIC ONLY".encode("utf-16le")
    file[0x30C:0x30C + len(title)] = title

    # Entry point is at file offset 0x510: MOV EAX, 'OGX'; HLT.
    file[0x510:0x516] = bytes((0xB8, 0x58, 0x47, 0x4F, 0x00, 0xF4))
    return bytes(file)


def make_xiso() -> bytes:
    image = bytearray(IMAGE_BYTES)
    descriptor = 32 * SECTOR
    image[descriptor:descriptor + len(MAGIC)] = MAGIC
    put32(image, descriptor + 0x14, ROOT_SECTOR)
    put32(image, descriptor + 0x18, SECTOR)
    struct.pack_into("<Q", image, descriptor + 0x1C, 0)
    image[descriptor + 0x7EC:descriptor + 0x7EC + len(MAGIC)] = MAGIC

    root = ROOT_SECTOR * SECTOR
    xbe = make_xbe()
    name = b"default.xbe"
    struct.pack_into("<HHIIBB", image, root, 0, 0, XBE_SECTOR, len(xbe), 0x20, len(name))
    image[root + 14:root + 14 + len(name)] = name
    image[XBE_SECTOR * SECTOR:XBE_SECTOR * SECTOR + len(xbe)] = xbe
    return bytes(image)


if __name__ == "__main__":
    output = Path(__file__).with_name("OGX_DIAGNOSTIC_ONLY.xiso")
    payload = make_xiso()
    output.write_bytes(payload)
    print(f"Created {output} ({len(payload)} bytes)")
