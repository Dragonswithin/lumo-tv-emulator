# SPDX-License-Identifier: GPL-2.0-or-later
"""What the guest did that no model of the emulator answers.

Read the table that hardware/lumo-ledger.h describes: accesses to addresses
with nothing behind them, the register blocks that the ARM cores used,
registers of secure code that the normal world touched, registers in pages
mapped as ordinary memory, and work that a decoder left out. The table starts
anew with each boot of the board. Reading touches no guest register.

A register block is only worth a line if known software never uses it.
sim/sx7a_registers.py lists the blocks of the stock system and of Lumo, so what
remains is either new code with a wrong address or a part that was not running
when the list was made.
"""
import os
import struct
from typing import NamedTuple

from .sx7a_pman import who
from .sx7a_registers import PROBES, STOCK_BLOCKS

PAGE = 0x93000
MAGIC = 0x3147444C  # "LDG1"
ROWS = 1000
HEAD = struct.Struct("<8I")
ROW = struct.Struct("<8I")
NOTHING, REGISTER, REFUSED, SECURE, MAPPED = 1, 2, 3, 4, 5
DEVICE = 31
SHOWN = 24

# REFUSED_... of lumo-ledger.h: what was left out, and what the number is.
REFUSED_AVC_SIZE = 13
REASONS = {1: ("stream format without a decoder", "configuration"), 2: ("pictures in an unsupported sample format", "format"),
           3: ("HEVC input straight from the demultiplexer", "task"), 4: ("unknown or damaged decoder commands", "word"),
           5: ("events lost in a full message ring", "event"), 6: ("no room for frame stores", "bytes"),
           7: ("VP9 frames that failed", "output word"),
           8: ("2D commands while the engine is held in reset", "command"),
           9: ("10-bit pictures that the TV's panel shows scrambled at this rate", "bytes per row"),
           10: ("stops of a media processor, which goes on here", "run bits"),
           11: ("VP9 frames after one with saved context 3, which the TV may not finish", "tiles at"),
           12: ("VP9 frames with a reference that the TV's driver never set", "tiles at"),
           REFUSED_AVC_SIZE: ("H.264 streams beyond the core's size limit", "coded size")}


class Event(NamedTuple):
    kind: int      # NOTHING, REGISTER, REFUSED, SECURE or MAPPED
    who: int       # security group of sim/sx7a_pman.py, or DEVICE
    place: int     # first address of the 256-byte block, or a key of REASONS
    first: int     # address or word of the first event
    reads: int     # for REFUSED the number of events
    writes: int
    pc: int        # program address of the first event, 0 for a device
    first_ms: int
    last_ms: int   # not kept for REGISTER


class Ledger(NamedTuple):
    nothing: tuple    # accesses to addresses with nothing there, except the loader's probe
    registers: tuple  # every register block that an ARM core used
    refused: tuple    # work that a decoder left out
    secure: tuple     # refused accesses to register pages of secure code
    mapped: tuple     # registers that a program maps as ordinary memory
    lost: int         # events without a row

    @property
    def foreign(self):
        """Register blocks that known software does not use."""
        return tuple(row for row in self.registers if row.place not in STOCK_BLOCKS)


def read(video):
    """The ledger, or None if the engines have none."""
    magic, _, used, lost, *_ = HEAD.unpack(os.pread(video, HEAD.size, PAGE))
    if magic != MAGIC:
        return None
    raw = os.pread(video, min(used, ROWS) * ROW.size, PAGE + HEAD.size)
    events = {NOTHING: [], REGISTER: [], REFUSED: [], SECURE: [], MAPPED: []}
    for key, *rest in ROW.iter_unpack(raw):
        events.get(key & 255, []).append(Event(key & 255, key >> 8, *rest))
    nothing = tuple(row for row in events[NOTHING] if row.place not in PROBES)
    return Ledger(nothing, tuple(events[REGISTER]), tuple(events[REFUSED]), tuple(events[SECURE]),
                  tuple(events[MAPPED]), lost)


def summary(ledger):
    """Short lines for the overview, none while there is nothing to report."""
    if ledger is None:
        return []
    lines = []
    if ledger.nothing:
        lines.append(f"No address  {sum(row.reads + row.writes for row in ledger.nothing):,} accesses · Memory")
    if ledger.secure:
        lines.append(f"Secure only {sum(row.reads + row.writes for row in ledger.secure):,} accesses refused · Memory")
    if ledger.mapped:
        lines.append(f"Wrong map   {len(ledger.mapped):,} register blocks · Memory")
    if ledger.foreign:
        lines.append(f"Registers   {len(ledger.foreign):,} unknown blocks · Memory")
    if ledger.refused:
        lines.append(f"Engines     {sum(row.reads for row in ledger.refused):,} refusals · Memory")
    return lines


def _accesses(row):
    name = "a device" if row.who == DEVICE else who(row.who)
    lines = [f"0x{row.first:08x} · {name} · {row.reads:,} read, {row.writes:,} written"]
    return lines + ([f"  Program     0x{row.pc:08x} at {row.first_ms / 1000:,.3f} s"] if row.pc else [])


def _listed(rows):
    lines = [line for row in rows[:SHOWN] for line in _accesses(row)]
    return lines + ([f"{len(rows) - SHOWN:,} more blocks"] if len(rows) > SHOWN else [])


def describe(ledger):
    """Lines for the board monitor."""
    if ledger is None:
        return ["Addresses     No report from these engines"]
    if ledger.nothing:
        lines = ["Addresses where nothing is. They read as zero.",
                 "A real TV can crash there."] + _listed(ledger.nothing)
    else:
        lines = ["Addresses     None without memory or registers"]
    if ledger.secure:
        lines += ["", "Refused registers. Only secure code may touch them."] + _listed(ledger.secure)
    if ledger.mapped:
        lines += ["", "Registers mapped as ordinary memory.",
                  "On a TV such writes can be lost, merged or late."] + _listed(ledger.mapped)
    foreign = ledger.foreign
    lines += ["", f"Registers     {len(ledger.registers):,} blocks used by the ARM",
              f"Unknown       {len(foreign):,} blocks that stock and Lumo do not use"] + _listed(foreign)
    if ledger.refused:
        lines += ["", "Work that a decoder or the 2D engine refused"]
    for row in ledger.refused:
        what, detail = REASONS.get(row.place, (f"work of kind {row.place}", "word"))
        value = f"{row.first >> 16} × {row.first & 0xffff}" if row.place == REFUSED_AVC_SIZE else f"0x{row.first:x}"
        lines += [f"{row.reads:,} × {what}", f"  First       {detail} {value} at {row.first_ms / 1000:,.3f} s"]
    if ledger.lost:
        lines.append(f"{ledger.lost:,} more events without a line")
    return lines
