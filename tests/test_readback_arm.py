# SPDX-License-Identifier: GPL-2.0-or-later
"""LUMO_CHECK_READBACK=1 python3 -B -m unittest tests.test_readback_arm

Boot four Cortex-A9 cores on a generated card. Each copies 256 bytes in
ARM state and 256 in Thumb state from a strongly ordered virtual alias.
The host supplies the same picture record as the decoder and checks both
the copied bytes and the classes reported by the running instructions.
"""
from contextlib import ExitStack
import os
from pathlib import Path
import struct
import tempfile
import time
import unittest
from unittest.mock import patch

from sim import demo, machine, readback, sx7a_pman

FRAME = 0x12300000
PICTURE = bytes((i * 17 + (i >> 8)) & 255 for i in range(2048))
GO, STATUS, COPY = 0x10000, 0x10004, 0x11000

PROGRAM = rf"""
.syntax unified
.arm
.cpu cortex-a9
.fpu neon
.text
boot:
    cpsid   if
    /* A shared short-descriptor table. Low RAM and code are write-back.
       The picture at virtual 0x30000000 is strongly ordered. */
    mov     r0, #0x20000
    ldr     r1, =0x11c0e
    str     r1, [r0]
    add     r1, r1, #0x100000
    str     r1, [r0, #4]
    ldr     r1, =({FRAME} | 0xc02)
    str     r1, [r0, #0xc00]
    dsb     sy
    ldr     r0, =0xf502415c
    ldr     r1, =(DEMO_ADDRESS + (run - boot))
    str     r1, [r0]
run:
    cpsid   if
    mrc     p15, 0, r11, c0, c0, 5
    and     r11, r11, #3
    mrc     p15, 0, r0, c1, c0, 2
    orr     r0, r0, #0xf00000
    mcr     p15, 0, r0, c1, c0, 2
    isb
    mov     r0, #0x40000000
    vmsr    fpexc, r0
    mov     r0, #0x20000
    mcr     p15, 0, r0, c2, c0, 0
    mov     r0, #1
    mcr     p15, 0, r0, c3, c0, 0
    mrc     p15, 0, r0, c1, c0, 0
    orr     r0, r0, #5
    mcr     p15, 0, r0, c1, c0, 0
    isb

    ldr     r10, ={STATUS}
    mov     r1, #1
    str     r1, [r10, r11, lsl #2]
    ldr     r0, ={GO}
1:  ldr     r1, [r0]
    cmp     r1, #0
    beq     1b
    dmb     sy
    mov     r0, #0x30000000
    ldr     r1, [r0, #2048]       /* outside the store */
    add     r0, r0, r11, lsl #9
    ldr     r9, ={COPY}
    add     r9, r9, r11, lsl #9

.macro copy_half
    /* Eight adjacent word loads must stay distinct from the next LDM. */
    .irp reg,r1,r2,r3,r4,r5,r6,r7,r8
    ldr     \reg, [r0], #4
    .endr
    stmia   r9!, {{r1-r8}}
    ldmia   r0!, {{r1-r8}}
    stmia   r9!, {{r1-r8}}
    vld1.8  {{d0-d3}}, [r0]!
    vld1.8  {{d4-d7}}, [r0]!
    vstmia  r9!, {{d0-d7}}
    vldmia  r0!, {{d0-d7}}
    vstmia  r9!, {{d0-d7}}
    vldmia  r0!, {{s0-s7}}
    vstmia  r9!, {{s0-s7}}
    ldmia   r0!, {{r1-r7}}
    stmia   r9!, {{r1-r7}}
    ldr     r1, [r0], #4          /* the previous tag must be clear */
    str     r1, [r9], #4
.endm
    copy_half
    adr     r1, thumb + 1
    bx      r1
.thumb
thumb:
    copy_half
    str     r1, [r0, #-4]         /* stores must not count as reads */
    dsb     sy
    mov     r1, #2
    str     r1, [r10, r11, lsl #2]
2:  wfi
    b       2b
.ltorg
"""


def card(work):
    for name in ("sx7a_loader.S", "sx7a_boot_media.S"):
        (work / name).symlink_to(demo.SOURCES / name)
    (work / "sx7a_boot.S").write_text(PROGRAM)
    with patch.object(demo, "SOURCES", work):
        return demo.create_card(work)


@unittest.skipUnless(os.environ.get("LUMO_CHECK_READBACK") == "1", "Needs the rebuilt ARM engine")
class Readback(unittest.TestCase):
    def wait(self, board, stage):
        deadline = time.monotonic() + 10
        while (states := struct.unpack("<4I", os.pread(board.ram, 16, STATUS))) != (stage,) * 4:
            board.poll()
            if time.monotonic() >= deadline:
                self.fail(f"Waiting for stage {stage}, cores {states}, loader {machine.read32(board.ram, 0x10100):#x}")
            time.sleep(.005)

    def test_loads(self):
        with tempfile.TemporaryDirectory() as work:
            image = card(Path(work))
            for enabled in (True, False):
                with patch.dict(os.environ), ExitStack() as stack:
                    if enabled:
                        os.environ["LUMO_READBACK"] = "1"
                    else:
                        os.environ.pop("LUMO_READBACK", None)
                    board = machine.Machine(stack, image)
                    self.wait(board, 1)
                    os.pwrite(board.ram, PICTURE, FRAME)
                    # Seed each counter's high half with the picture generation.
                    record = readback.FRAME.pack(1, 1, 0, FRAME, len(PICTURE), 0, 0, 0, *([1 << 32] * 20))
                    os.pwrite(board.video, record, readback.PAGE + readback.FRAME.size)
                    os.pwrite(board.video, struct.pack("<I", 1), readback.PAGE + 4)
                    os.pwrite(board.ram, struct.pack("<I", 1), GO)
                    self.wait(board, 2)
                    self.assertEqual(os.pread(board.ram, len(PICTURE), COPY), PICTURE)
                    loads = sx7a_pman.uncached(board.video)["strongly ordered", "loads"]
                    self.assertEqual(loads.bytes, len(PICTURE) + 4 * 4)
                    report = readback.read(board.video)
                    if enabled:
                        # Each half uses 36 scalar, 32 LDM, 96 NEON32, 64 NEON64 and 28 other bytes.
                        self.assertEqual(report["pictures"][0]["cores"], [[72, 64, 192, 128, 56]] * 4)
                    else:
                        self.assertIsNone(report)
