#!/usr/bin/env python3
"""Create a tiny, redistributable PS-X EXE disc for DreamPSX smoke testing."""
from pathlib import Path
import struct
import sys

SECTOR = 2048
SECTORS = 24
ROOT_LBA = 20
SYSTEM_LBA = 21
EXE_LBA = 22
EXE_HEADER = 0x800
LOAD_ADDRESS = 0x80010000

def put_both32(buf, offset, value):
    struct.pack_into("<I", buf, offset, value)
    struct.pack_into(">I", buf, offset + 4, value)

def directory_record(lba, size, flags, name):
    length = 33 + len(name) + (1 if len(name) % 2 == 0 else 0)
    record = bytearray(length)
    record[0] = length
    put_both32(record, 2, lba)
    put_both32(record, 10, size)
    record[25] = flags
    record[28] = 1
    record[31] = 1
    record[32] = len(name)
    record[33:33 + len(name)] = name
    return bytes(record)

def make_psx_exe():
    # Draw red, green and blue 80x80 rectangles through PS1 GP0,
    # then idle. This exercises CPU stores, GP0 command parsing,
    # VRAM writes and RGB555-to-Dreamcast RGB565 scanout.
    words = [
        0x3C081F80,  # lui t0, 0x1f80
        0x35081810,  # ori t0, t0, 0x1810 (GPU GP0)

        # Red rectangle at (40, 40).
        0x3C090200,  # lui t1, 0x0200 (GP0 fill rectangle)
        0x352900FF,  # ori t1, t1, 0x00ff (red)
        0xAD090000,  # sw t1, 0(t0)
        0x3C090028,  # lui t1, 0x0028 (y = 40)
        0x35290028,  # ori t1, t1, 40 (x = 40)
        0xAD090000,  # sw t1, 0(t0)
        0x3C090050,  # rectangle height = 80
        0x35290050,  # rectangle width = 80
        0xAD090000,  # sw t1, 0(t0)

        # Green rectangle at (120, 40).
        0x3C090200,
        0x3529FF00,  # green
        0xAD090000,
        0x3C090028,
        0x35290078,  # x = 120
        0xAD090000,
        0x3C090050,
        0x35290050,
        0xAD090000,

        # Blue rectangle at (200, 40).
        0x3C0902FF,  # blue
        0x35290000,
        0xAD090000,
        0x3C090028,
        0x352900C8,  # x = 200
        0xAD090000,
        0x3C090050,
        0x35290050,
        0xAD090000,

        0x1000FFFF,  # beq zero, zero, self
        0x00000000,  # delay-slot NOP
    ]
    code = struct.pack("<" + "I" * len(words), *words)
    image = bytearray(EXE_HEADER + len(code))
    image[:8] = b"PS-X EXE"
    struct.pack_into("<I", image, 0x10, LOAD_ADDRESS)
    struct.pack_into("<I", image, 0x14, 0x80018000)
    struct.pack_into("<I", image, 0x18, LOAD_ADDRESS)
    struct.pack_into("<I", image, 0x1C, len(code))
    struct.pack_into("<I", image, 0x30, 0x801FFF00)
    struct.pack_into("<I", image, 0x34, 0x100)
    image[EXE_HEADER:] = code
    return bytes(image)
def build(output):
    output.mkdir(parents=True, exist_ok=True)
    exe = make_psx_exe()
    system_cnf = b"BOOT = cdrom:\\BOOT.EXE;1\r\n"
    image = bytearray(SECTORS * SECTOR)

    # Primary Volume Descriptor at LBA 16.
    pvd = memoryview(image)[16 * SECTOR:17 * SECTOR]
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[40:53] = b"DREAMPSX DEMO"
    put_both32(pvd, 80, SECTORS)
    pvd[156:190] = directory_record(ROOT_LBA, SECTOR, 2, bytes([0]))

    # Volume Descriptor Set Terminator at LBA 17.
    terminator = memoryview(image)[17 * SECTOR:18 * SECTOR]
    terminator[0] = 255
    terminator[1:6] = b"CD001"
    terminator[6] = 1

    # Root directory: '.', '..', SYSTEM.CNF and BOOT.EXE.
    root = memoryview(image)[ROOT_LBA * SECTOR:(ROOT_LBA + 1) * SECTOR]
    offset = 0
    for entry in (
        directory_record(ROOT_LBA, SECTOR, 2, bytes([0])),
        directory_record(ROOT_LBA, SECTOR, 2, bytes([1])),
        directory_record(SYSTEM_LBA, len(system_cnf), 0, b"SYSTEM.CNF;1"),
        directory_record(EXE_LBA, len(exe), 0, b"BOOT.EXE;1"),
    ):
        root[offset:offset + len(entry)] = entry
        offset += len(entry)

    image[SYSTEM_LBA * SECTOR:SYSTEM_LBA * SECTOR + len(system_cnf)] = system_cnf
    image[EXE_LBA * SECTOR:EXE_LBA * SECTOR + len(exe)] = exe
    # Split the image at a sector boundary so the generated test disc
    # exercises continuous logical LBAs across two independent BIN files.
    split = ROOT_LBA * SECTOR
    (output / "GAME-1.BIN").write_bytes(image[:split])
    (output / "GAME-2.BIN").write_bytes(image[split:])
    (output / "GAME.CUE").write_text(
        'FILE "GAME-1.BIN" BINARY\n'
        'TRACK 01 MODE1/2048\n'
        'INDEX 01 00:00:00\n'
        'FILE "GAME-2.BIN" BINARY\n'
        'TRACK 02 MODE1/2048\n'
        'INDEX 01 00:00:00\n',
        encoding="ascii",
    )

if __name__ == "__main__":
    destination = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("disc-root")
    build(destination)
