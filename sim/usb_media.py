# SPDX-License-Identifier: GPL-2.0-or-later
"""Read-only, session-local FAT32 sticks for the external USB ports."""

from dataclasses import dataclass
import io
import os
import shutil
import struct
import tempfile

from . import firmware, profile

SECTOR = 512
PARTITION = 2048
RESERVED = 32
CLUSTER = 4096
CHUNK = 2 * profile.MIB


@dataclass(frozen=True)
class Drive:
    fd: int
    label: str
    size: int
    root: int
    files: tuple  # (offset, length) for each file in bytes, excluding cluster padding


def _put(fd, data, offset):
    if os.pwrite(fd, data, offset) != len(data):
        raise OSError("Incomplete virtual USB write")


def _volume(fd, size):
    """One MBR partition, a FAT32 boot record, two allocation tables and a root cluster."""
    sectors = size // SECTOR - PARTITION
    fat_sectors = ((sectors // (CLUSTER // SECTOR) + 2) * 4 + SECTOR - 1) // SECTOR
    clusters = (sectors - RESERVED - 2 * fat_sectors) // (CLUSTER // SECTOR)
    start = SECTOR * PARTITION
    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x20\x21\x00", 0x0c, b"\xfe\xff\xff", PARTITION, sectors)
    mbr[510:] = b"\x55\xaa"
    _put(fd, mbr, 0)
    boot = bytearray(SECTOR)
    boot[:11] = b"\xeb\x58\x90LUMO TV "
    struct.pack_into("<HBHBHHBHHHIIIHH", boot, 11, SECTOR, CLUSTER // SECTOR, RESERVED,
                     2, 0, 0, 0xf8, 0, 63, 255, PARTITION, sectors, fat_sectors, 0, 0)
    struct.pack_into("<IHH", boot, 44, 2, 1, 6)
    struct.pack_into("<BBBI11s8s", boot, 64, 0x80, 0, 0x29, 1, b"LUMO TV    ", b"FAT32   ")
    boot[510:] = b"\x55\xaa"
    for copy in (0, 6):
        _put(fd, boot, start + SECTOR * copy)
    fat = bytearray(SECTOR * fat_sectors)
    struct.pack_into("<III", fat, 0, 0x0ffffff8, 0xffffffff, 0x0fffffff)
    return fat, clusters, start + RESERVED * SECTOR


def _record(root, name, short, first, length):
    """Keep the exact long filename beside a fixed ASCII 8.3 alias."""
    check = 0
    for c in short:
        check = (((check & 1) << 7) + (check >> 1) + c) & 255
    if not (1 <= len(name) <= 120 and len(short) == 11):
        raise ValueError("Unsupported USB filename")
    count = (len(name) + 12) // 13
    for index in reversed(range(count)):
        chars = name[13 * index:13 * (index + 1)].encode("utf-16-le")
        if len(chars) < 26:
            chars = (chars + b"\0\0").ljust(26, b"\xff")
        sequence = index + 1 | (0x40 if index + 1 == count else 0)
        root.extend(struct.pack("<B10sBBB12sH4s", sequence, chars[:10], 0xf, 0, check,
                                chars[10:22], 0, chars[22:]))
    row = bytearray(32)
    row[:11] = short
    row[11] = 0x21
    # Constant creation and modification dates. No user or host timestamps.
    for pos in (16, 18, 24):
        struct.pack_into("<H", row, pos, 0x5021)
    struct.pack_into("<H", row, 20, first >> 16)
    struct.pack_into("<HI", row, 26, first & 0xffff, length)
    root.extend(row)


def _write(fd, size, members, progress):
    fat, clusters, offset = _volume(fd, size)
    directory = offset + 2 * len(fat)
    root = bytearray(b"LUMO TV    \x08" + bytes(20))
    files = []
    next_cluster = 3
    total = sum(length for _, _, length, _ in members)
    done = 0
    if progress:
        progress(0, total)
    for name, alias, length, reader in members:
        count = (length + CLUSTER - 1) // CLUSTER
        if next_cluster + count > clusters + 2:
            raise ValueError("Virtual USB volume is full")
        _record(root, name, alias, next_cluster if count else 0, length)
        last = next_cluster + count - 1
        for cluster in range(next_cluster, last + 1):
            entry = cluster + 1 if cluster < last else 0x0fffffff
            struct.pack_into("<I", fat, cluster * 4, entry)
        start = directory + (next_cluster - 2) * CLUSTER
        files.append((start, length))
        for position in range(0, length, CHUNK):
            expected = min(CHUNK, length - position)
            data = reader.read(expected)
            if len(data) != expected:
                raise ValueError("Truncated USB file")
            _put(fd, data, start + position)
            done += expected
            if progress:
                progress(done, total)
        if reader.read(1):
            raise ValueError("USB file exceeds its declared size")
        next_cluster += count
    if len(root) > CLUSTER:
        raise ValueError("Too many virtual USB files")
    _put(fd, root, directory)
    for copy in (0, 1):
        _put(fd, fat, offset + copy * len(fat))
    info = bytearray(SECTOR)
    struct.pack_into("<I", info, 0, 0x41615252)
    struct.pack_into("<III", info, 484, 0x61417272, clusters - (next_cluster - 2), next_cluster)
    info[-2:] = b"\x55\xaa"
    for copy in (1, 7):
        _put(fd, info, (PARTITION + copy) * SECTOR)
    return directory, tuple(files)


def _drive(stack, label, members, progress=None):
    used = sum(length for _, _, length, _ in members)
    unit = 256 * profile.MIB
    size = max(2, (used + 16 * profile.MIB + unit - 1) // unit) * unit
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as work:
        if shutil.disk_usage(work).free < used + 8 * profile.MIB:
            raise OSError("Allow more room in /var/tmp for the virtual USB drive.")
        with tempfile.TemporaryFile(dir=work, buffering=0) as temp:
            temp.truncate(size)
            root, files = _write(temp.fileno(), size, members, progress)
            # The input stream and the writable descriptor close before the
            # guest starts. Only a read-only fd to this unlinked file survives.
            fd = os.open(f"/proc/self/fd/{temp.fileno()}", os.O_RDONLY | os.O_CLOEXEC)
            stack.callback(os.close, fd)
    return Drive(fd, label, size, root, files)


def update_drive(stack, path, model=profile.DEFAULT, progress=None):
    with firmware.open_image(path, model) as (info, stream):
        if not info.update:
            raise ValueError("Choose an update ZIP or UTV here. Full cards go in the base image field.")
        files = [(info.name, b"UPDATE~1UTV", info.size, stream),
                 (firmware.SELECTOR, b"UPDATE~1TXT", len(info.selector), io.BytesIO(info.selector))]
        return _drive(stack, "USB update", files, progress)


def sample_drive(stack):
    """One original 320 × 180 RGB chart plus a plain text label."""
    row = b"".join(bytes.fromhex(rgb)[::-1] * 40 for rgb in
                   ("ffffff", "ffff00", "00ffff", "00ff00", "ff00ff", "ff0000", "0000ff", "000000"))
    pixels = row * 180
    header = struct.pack("<2sIHHIIIIHHIIIIII", b"BM", 54 + len(pixels), 0, 0, 54, 40, 320, 180,
                         1, 24, 0, len(pixels), 0, 0, 0, 0)
    files = (("Color bars.bmp", b"COLORS  BMP", header + pixels),
             ("Read me.txt", b"README  TXT", b"Lumo TV Emulator\r\nRead-only virtual USB sample\r\n"))
    return _drive(stack, "Sample drive", [(n, s, len(b), io.BytesIO(b)) for n, s, b in files])
