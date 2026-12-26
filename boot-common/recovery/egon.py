#!/usr/bin/env python3
"""Package a D1s SRAM program with its BootROM eGON header."""

import argparse
import gzip
import struct
import subprocess
from pathlib import Path


def pack_spl(program: bytes, layout=None, unified=False) -> bytes:
    header_size = 0x60
    length = (len(program) + header_size + 1023) & ~1023
    if layout:
        start = 0x20000
        append = layout["__logo_append"] - start
        limit = layout["__stack_bottom"] - start
        slot = 0x80 - header_size
        if (layout["srgn_bootinfo"] != start + 0x80 or
                program[slot - 8:slot] != struct.pack("<4sI", b"BI01", 768) or
                program[slot:slot + 768] != bytes(768)):
            raise ValueError("invalid BMC bootinfo slot in the first eGON page")
        if (layout["_start"] != start + header_size or
                start + header_size + len(program) > layout["__bss_start"] or
                not layout["__bss_start"] <= layout["__bss_end"] <= start + append or
                append & 1023 or limit != 0x1e000 or
                layout["__stack_top"] - layout["__stack_bottom"] != 8192 or
                append + 65536 > limit):
            raise ValueError("linked SRAM layout cannot fit the Logo and stack")
        length = limit if unified else append
    if not program or length > 128 * 1024:
        raise ValueError("SPL must fit in 128 KiB")
    image = bytearray(length)
    struct.pack_into("<I8sII", image, 0, 0x0600006F, b"eGON.BT0", 0x5F0A6C39, length)
    if layout:
        struct.pack_into("<4sIII", image, 0x30, b"SC8L", append, limit, 0)
    image[header_size:header_size + len(program)] = program
    struct.pack_into("<I", image, 12, sum(struct.unpack(f"<{length // 4}I", image)) & 0xffffffff)
    return bytes(image)


def add_rescue(image, end, bridge):
    if (not 36 <= len(bridge) <= 32768 or bridge[12:20] != b"EPBRG001" or
            bridge[24:28] != b"WEB1" or bridge[32:36] != b"RSC1" or
            any(bridge[i] != 0x6f for i in (0, 4, 8, 20, 28))):
        raise ValueError("unified srgnboot needs a BootInfo-capable bridge")
    compressed = gzip.compress(bridge, compresslevel=9, mtime=0)
    offset = (end + 3) & ~3
    length = (offset + len(compressed) + 1023) & ~1023
    if length > len(image):
        raise ValueError("compressed bridge overlaps srgnboot stack")
    del image[length:]
    struct.pack_into("<I", image, 16, length)
    struct.pack_into("<4sIII", image, 0x30, b"SC8S", length, 0x1e000, 0)
    struct.pack_into("<4sIII", image, 0x40, b"RVB1", offset, len(compressed), len(bridge))
    image[offset:offset + len(compressed)] = compressed
    return offset + len(compressed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--payload", type=Path)
    parser.add_argument("--bridge", type=Path)
    parser.add_argument("--logo-elf", type=Path)
    parser.add_argument("--nm", default="nm")
    args = parser.parse_args()
    symbols = None
    if args.logo_elf:
        rows = subprocess.check_output([args.nm, "--defined-only", str(args.logo_elf)], text=True)
        symbols = {name: int(value, 16) for value, _, name in
                   (line.split(maxsplit=2) for line in rows.splitlines())}
    if args.bridge and (not args.payload or not symbols):
        parser.error("--bridge requires --payload and --logo-elf")
    image = bytearray(pack_spl(args.program.read_bytes(), symbols, args.bridge is not None))
    if args.payload:
        data = args.payload.read_bytes()
        if not data or len(data) != symbols["__late_end"] - symbols["__late"]:
            raise ValueError("invalid DDR payload")
        packed = gzip.compress(data, compresslevel=9, mtime=0)
        start = symbols["__packed"] - 0x20000
        end = start + 4 + len(packed)
        if end > len(image):
            raise ValueError(f"compressed srgnboot exceeds payload budget by {end - len(image)} bytes")
        struct.pack_into("<I", image, start, len(packed))
        image[start + 4:end] = packed
        if args.bridge:
            end = add_rescue(image, end, args.bridge.read_bytes())
        struct.pack_into("<I", image, 12, 0x5f0a6c39)
        struct.pack_into("<I", image, 12, sum(struct.unpack(f"<{len(image)//4}I", image)) & 0xffffffff)
        budget = 0x1e000 if args.bridge else len(image)
        print(f"srgnboot SRAM used {end}, image {len(image)}, spare {budget-end}, Logo 65536")
    args.output.write_bytes(image)
