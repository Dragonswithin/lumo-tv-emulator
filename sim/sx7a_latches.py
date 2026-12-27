# SPDX-License-Identifier: GPL-2.0-or-later
"""Accepted graphics pages on the M60's two mixer layers.

Read the host-only rings in hardware/lumo-latches.h. Each entry names the
page the mixer accepted at a scheduled ARM raster edge. The display may
subsequently cover it, and different pages can have identical pixels.
No polling of guest registers, display captures or host clock needed.
"""
from dataclasses import dataclass
import os
import struct


BASE = 0x70000
BANK = 0x10000
CAPACITY = 1024
HEADER = struct.Struct("<4sIQ")
ROW = struct.Struct("<Q9I")
MENU = 1 << 31
MASK = (1 << 32) - 1


@dataclass(frozen=True)
class Latch:
    ns: int
    switch: int
    address: int
    source: tuple[int, int]
    target: tuple[int, int]
    stride: int
    menu: bool
    millihz: int
    segment: int
    edge: int
    skipped: int

    @property
    def generation(self):
        return self.switch >> 2


@dataclass(frozen=True)
class History:
    secondary: bool
    total: int
    pages: tuple[Latch, ...]

    def since(self, before):
        """Only new requests, excluding the idle gap preceding this operation."""
        count = self.total - before.total
        if self.secondary != before.secondary or count < 0:
            raise ValueError("Different layer or reset mixer")
        if count + bool(before.pages) > len(self.pages):
            raise ValueError("Earlier latch has left the history")
        if before.pages and self.pages[-count - 1] != before.pages[-1]:
            raise ValueError("Earlier latch does not match this boot")
        return self.pages[-count:] if count else ()


def _size(word):
    return word >> 16, word & 65535


def read(video, *, secondary=False, limit=CAPACITY):
    """Read the latest accepted pages of one layer. Older engines have no ring.

    Retry an overlapping write. A reset or a short file must never turn an
    incomplete history into an apparent zero-gap result.
    """
    if not 1 <= limit <= CAPACITY:
        raise ValueError("Invalid latch history length")
    base = BASE + (BANK if secondary else 0)
    for _ in range(3):
        header = os.pread(video, HEADER.size, base)
        if len(header) != HEADER.size:
            return None
        magic, sequence, total = HEADER.unpack(header)
        if magic != b"LAT1":
            return None
        if sequence != ((2 * total) & MASK):
            continue
        length = min(total, limit)
        first = (total - length) % CAPACITY
        n = min(length, CAPACITY - first)
        raw = os.pread(video, n * ROW.size, base + HEADER.size + first * ROW.size)
        if length > n:
            raw += os.pread(video, (length - n) * ROW.size, base + HEADER.size)
        if len(raw) != length * ROW.size or header != os.pread(video, HEADER.size, base):
            continue
        pages = []
        for ns, switch, addr, source, target, stride, clock, segment, edge, skipped in ROW.iter_unpack(raw):
            expected = (total - length + len(pages) + 1) % (1 << 30)
            if (switch >> 2 != expected or not switch & 3 or not clock & ~MENU or
                    (secondary and clock & MENU) or not addr or not stride):
                return None
            pages.append(Latch(ns, switch, addr, _size(source), _size(target), stride,
                               bool(clock & MENU), clock & ~MENU, segment, edge, skipped))
        return History(secondary, total, tuple(pages))
    return None


@dataclass(frozen=True)
class Cadence:
    gaps_ns: tuple[int, ...]
    edges: tuple[int, ...]
    skipped: int
    repeated: int
    breaks: int

    @property
    def rate(self):
        """Accepted requests per virtual second, including holds within a segment."""
        return 1e9 * len(self.gaps_ns) / sum(self.gaps_ns) if self.gaps_ns else None


def measure(pages):
    """Keep holds and CPU/GPU handoffs. Split on an inactive plane or clock change."""
    gaps, edges = [], []
    skipped = repeated = breaks = 0
    for old, new in zip(pages, pages[1:]):
        if new.generation != (old.generation + 1) % (1 << 30):
            raise ValueError("Missing layer generation")
        if new.segment != old.segment:
            breaks += 1
            continue
        periods = (new.edge - old.edge) & MASK
        missed = (new.skipped - old.skipped) & MASK
        if (new.ns <= old.ns or not periods or missed >= periods or
                new.menu != old.menu or new.millihz != old.millihz):
            raise ValueError("Inconsistent layer clock")
        gaps.append(new.ns - old.ns)
        edges.append(periods)
        skipped += missed
        repeated += old.address == new.address
    return Cadence(tuple(gaps), tuple(edges), skipped, repeated, breaks)


def lines(history):
    """Compact board reading. The full history stays in the virtual board."""
    if not history or not history.pages:
        return []
    try:
        stats = measure(history.pages)
    except ValueError:
        return []
    last = history.pages[-1]
    name = "Overlay" if history.secondary else "Primary"
    raster = "menu" if last.menu else "picture"
    text = [f"{name} latches  {history.total:,}",
            f"Last source    {last.source[0]} × {last.source[1]}",
            f"Last target    {last.target[0]} × {last.target[1]}",
            f"Last clock     {raster} {last.millihz / 1000:.3f} Hz"]
    if stats.breaks:
        text.append(f"Layer breaks   {stats.breaks}")
    if stats.gaps_ns:
        gaps = sorted(stats.gaps_ns)
        p95 = gaps[(len(gaps) * 95 - 1) // 100]
        bins = [stats.edges.count(i) for i in range(1, 5)]
        bins.append(len(gaps) - sum(bins))
        text.extend([f"Recent gaps    {len(gaps)} including holds",
                     f"Edges 1/2/3/4/5+  {'/'.join(map(str, bins))}",
                     f"Mean rate      {stats.rate:.2f} latches/s",
                     f"95th / max     {p95 / 1e6:.2f} / {gaps[-1] / 1e6:.2f} ms",
                     f"Skipped edges  {stats.skipped}",
                     f"Same address   {stats.repeated}"])
    return text
