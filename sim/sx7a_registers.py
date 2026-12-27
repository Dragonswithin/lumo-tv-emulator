# SPDX-License-Identifier: GPL-2.0-or-later
"""The register blocks of the M60-D1 that known software uses.

A block is 256 bytes of the registers from 0xf0000000, as the ARM cores see
them. The list holds every block that the stock system touched in the emulator
between power-on and its home screen, without a network, and the ones of
Lumo's released system. sim/sx7a_ledger.py reports any other block, because
new code with a wrong address looks the same as a stock part that did not run.

To extend the list, take the blocks from the ledger of a run whose software
is known to be right. Each entry is a block number, the address without its
last two digits, or a range of them with both ends.
"""

BLOCKS = """
    f00130-f00131 f00140 f10410-f10411 f10440-f10450 f10470 f50000 f5003f-f50040 f50051-f50054
    f5005f f50062 f50068-f50069 f50081-f50084 f5008f f50092 f50098-f50099 f500e0 f500e8-f500ea
    f500ec f500ee-f500ef f50200 f50202 f50206-f50208 f5020a f5020f-f50211 f50213-f50216
    f5021f-f50220 f50222 f50226-f50227 f5022a f5022f-f50231 f50233-f50236 f5023f-f50241 f50261
    f50270 f502b0 f502c0 f502d0 f502e0 f502f1 f50300-f50302 f50310 f5031f-f50320 f50361-f50364
    f5036f f503a0 f503a2 f503aa f503af-f503b1 f503b3-f503b6 f503bf f5080f f50850 f508a0 f508a2
    f508a4 f508b0 f50900-f50974 f50980 f50990-f50992 f50998-f50999 f50b00 f520c1-f520c2 f520cd
    f60010 f9301c-f9301d f9381c-f9381d f94000 f94c00 f95000 f95400 f95404-f95408 f95410 f95418
    f95600-f95601 f9570a f96004-f96005 f96010-f96011 f96014-f96015 f96018-f96019 f96020-f96021
    f96810-f96811 f96814-f96815 f96818-f96819 f96820-f96821 f99000 f99004 f99008 f9900c f99010
    f9a000-f9a001 f9a004-f9a005 fb0000 fb0055 fb0081 fb00a4 fb0500
"""

# The stock boot loader writes and reads here to find the end of its memory.
PROBES = frozenset((0x60000000,))


def _numbers(text):
    for entry in text.split():
        first, _, last = entry.partition("-")
        yield from range(int(first, 16), int(last or first, 16) + 1)


STOCK_BLOCKS = frozenset(number << 8 for number in _numbers(BLOCKS))
