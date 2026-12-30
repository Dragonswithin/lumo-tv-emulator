# SPDX-License-Identifier: GPL-2.0-or-later
"""LUMO_CHECK_READBACK=1 python3 -B -m unittest tests.test_readback_arm

Boot four Cortex-A9 cores on a generated card. Each copies 256 bytes in
ARM state and 256 in Thumb state from a strongly ordered virtual alias.
One core then copies a 1920 × 1088 NV12 picture with scalar loads.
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
WIDTH, ROWS, FULL_COPY = 1920, 1088, 0x200000
FULL_SIZE = WIDTH * ROWS * 3 // 2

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
    /* Three more write-back sections for FULL_COPY. */
    .irp offset,8,12,16
    add     r1, r1, #0x100000
    str     r1, [r0, #\offset]
    .endr
    ldr     r1, =({FRAME} | 0xc02)
    .irp offset,0xc00,0xc04,0xc08
    str     r1, [r0, #\offset]
    add     r1, r1, #0x100000
    .endr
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
    /* A distinct read of nine words is outside the measured LDM size. */
    ldmia   r0, {{r1-r8,r12}}
    add     r2, r10, #16
    str     r12, [r2, r11, lsl #2]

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
    cmp     r11, #0
    bne     park
    ldr     r2, ={GO}
2:  ldr     r1, [r2]
    cmp     r1, #2
    bne     2b
    dmb     sy
    mov     r0, #0x30000000
    ldr     r9, ={FULL_COPY}
    ldr     r2, ={FULL_SIZE // 4}
3:  ldr     r1, [r0], #4
    str     r1, [r9], #4
    subs    r2, r2, #1
    bne     3b
    dsb     sy
    mov     r1, #3
    str     r1, [r10]
park:
    wfi
    b       park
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
    def wait(self, board, expected):
        deadline = time.monotonic() + 10
        while (states := struct.unpack("<4I", os.pread(board.ram, 16, STATUS))) != expected:
            board.poll()
            if time.monotonic() >= deadline:
                self.fail(f"Waiting for {expected}, cores {states}, loader {machine.read32(board.ram, 0x10100):#x}")
            time.sleep(.005)

    def publish(self, board, number, picture, pitch=0, rows=0):
        # Retire the previous frame. Seed the high half of each new
        # counter with the picture generation before releasing the cores.
        slot = readback.PAGE + number * readback.FRAME.size
        if number > 1:
            os.pwrite(board.video, bytes(4), slot - readback.FRAME.size + 4)
        os.pwrite(board.ram, picture, FRAME)
        record = readback.FRAME.pack(number, number, 0, FRAME, len(picture), 0, pitch, rows, *([number << 32] * 20))
        os.pwrite(board.video, record, slot)
        os.pwrite(board.video, struct.pack("<I", number), readback.PAGE + 4)
        os.pwrite(board.ram, struct.pack("<I", number), GO)

    def test_loads(self):
        with tempfile.TemporaryDirectory() as work:
            image = card(Path(work))
            nv12 = bytes(range(256)) * (WIDTH * ROWS // 256) + bytes([96, 160]) * (WIDTH * ROWS // 4)
            for enabled in (True, False):
                with patch.dict(os.environ), ExitStack() as stack:
                    if enabled:
                        os.environ["LUMO_READBACK"] = "1"
                    else:
                        os.environ.pop("LUMO_READBACK", None)
                    board = machine.Machine(stack, image)
                    self.wait(board, (1,) * 4)
                    self.publish(board, 1, PICTURE)
                    self.wait(board, (2,) * 4)
                    self.assertEqual(os.pread(board.ram, len(PICTURE), COPY), PICTURE)
                    for core in range(4):
                        i = 512 * core + 32
                        self.assertEqual(os.pread(board.ram, 4, STATUS + 16 + 4 * core), PICTURE[i:i + 4])
                    self.publish(board, 2, nv12, WIDTH, ROWS)
                    self.wait(board, (3, 2, 2, 2))
                    self.assertEqual(os.pread(board.ram, FULL_SIZE, FULL_COPY), nv12)
                    loads = sx7a_pman.uncached(board.video)["strongly ordered", "loads"]
                    self.assertEqual(loads.bytes, len(PICTURE) + 4 * (4 + 36) + FULL_SIZE)
                    report = readback.read(board.video)
                    if enabled:
                        small, full = report["pictures"]
                        # Each half adds 28 other bytes to the nine-word LDM.
                        self.assertEqual(small["cores"], [[72, 64, 192, 128, 92]] * 4)
                        self.assertEqual(full["cores"], [[FULL_SIZE, 0, 0, 0, 0]] + [[0] * 5] * 3)
                        self.assertEqual(full["result"], "MISSED")
                        self.assertAlmostEqual(full["low_ms"], FULL_SIZE / 20_700)
                    else:
                        self.assertIsNone(report)
