# SPDX-License-Identifier: GPL-2.0-or-later
"""What the chip's memory guard stopped, and what uncached memory cost.

Read the two host-only reports of the engines: hardware/lumo-pman.h counts
the accesses that the guard (pman) stopped, hardware/lumo-uncached.h the
loads and stores of the ARM cores outside their caches. Both start anew
with each boot of the board. Reading touches no guest register.

On a real M60-D1 a stopped access can restart the TV, so `short` belongs
where a user sees it without looking for it.
"""
import os
import struct
from typing import NamedTuple

PAGE = 0x90000
MAGIC = 0x314E4D50  # "PMN1"
ROWS = 64
ROW = struct.Struct("<8I")
HEAD = struct.Struct("<48I")
UNCACHED = 0x91000
CORES = struct.Struct("<72Q")
FILL = 0x1000
KINDS = ("write", "read", "instruction fetch", "content")

GROUPS = {0: "JTAG", 1: "AV processor", 2: "ARM, secure state", 3: "ARM", 4: "display processor",
          5: "MVED processor", 7: "DMA gate", 8: "graphics", 9: "video decoders", 10: "stream processor",
          11: "stream processor, reading", 12: "flash", 13: "security engine", 14: "security engine, reading",
          16: "USB", 17: "Ethernet", 18: "SD and SPI", 23: "menu layers", 27: "sound", 29: "2D engine"}


class Stopped(NamedTuple):
    group: int
    kind: str
    fill: bool     # the read before a cached write, which no program asked for
    low: int
    high: int
    count: int
    regions: int   # mask of the regions that cover the first address
    pc: int        # address of the instruction, 0 for a device
    first_ms: int
    last_ms: int


class Guard(NamedTuple):
    counts: dict   # stopped accesses of each group
    rows: tuple    # Stopped, in the order of their first access
    lost: int      # accesses without a row of their own


class Uncached(NamedTuple):
    accesses: int
    bytes: int
    ns: int        # TV time


def read(video):
    """The guard's report, or None if the engines have none or it is being written."""
    for _ in range(3):
        head = HEAD.unpack(os.pread(video, HEAD.size, PAGE))
        if head[0] != MAGIC:
            return None
        used = min(head[4], ROWS)
        raw = os.pread(video, used * ROW.size, PAGE + HEAD.size)
        again = HEAD.unpack(os.pread(video, HEAD.size, PAGE))
        if not head[3] & 1 and again[3] == head[3]:
            break
    else:
        return None
    rows = tuple(Stopped(key & 31, KINDS[key >> 8 & 3], bool(key & FILL), low, high, count, regions, pc, first, last)
                 for key, low, high, count, regions, pc, first, last in ROW.iter_unpack(raw))
    return Guard({group: count for group, count in enumerate(head[16:]) if count}, rows, head[5])


def uncached(video):
    """Totals of all cores as {(type, access): Uncached}."""
    words = CORES.unpack(os.pread(video, CORES.size, UNCACHED))
    return {(name, access): Uncached(*(sum(words[18 * core + 6 * i + 3 * j + k] for core in range(4))
                                       for k in range(3)))
            for i, name in enumerate(("buffered", "device", "strongly ordered")) for j, access in enumerate(("loads", "stores"))}


def short(guard):
    """One line for the overview, or None while nothing was stopped."""
    if guard is None or not guard.counts:
        return None
    return f"Guard       {sum(guard.counts.values()):,} accesses stopped · Memory"


def who(group):
    return GROUPS.get(group, f"group {group}")


def _row(row):
    what = "read for a cached write" if row.fill else row.kind
    where = f"0x{row.low:08x}" + (f" to 0x{row.high:08x}" if row.high != row.low else "")
    lines = [f"{who(row.group)} · {row.count:,} × {what}", f"  At          {where}"]
    if row.pc:
        lines.append(f"  Program     0x{row.pc:08x}")
    return lines + [f"  Time        {row.first_ms / 1000:,.3f} s to {row.last_ms / 1000:,.3f} s"]


def describe(guard, totals=None):
    """Lines for the board monitor."""
    if guard is None:
        lines = ["Memory guard  No report from these engines"]
    elif not guard.counts:
        lines = ["Memory guard  No access stopped"]
    else:
        lines = [f"Memory guard  {sum(guard.counts.values()):,} accesses stopped",
                 "A real TV can restart after one of these."]
        for row in guard.rows:
            lines += _row(row)
        if guard.lost:
            lines.append(f"{guard.lost:,} more accesses in other places")
    used = [(name, access, total) for (name, access), total in (totals or {}).items() if total.accesses]
    if used:
        lines += ["", "Uncached memory, ARM, in TV time"]
        lines += [f"{name.capitalize() + ' ' + access:<24}{total.bytes / 1e6:>9,.1f} MB {total.ns / 1e6:>9,.0f} ms"
                  for name, access, total in used]
    return lines
