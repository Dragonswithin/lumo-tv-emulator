# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the standby controller as a process with a small synthetic program.

This checks what the C++ model tests cannot: that native/controller.cpp loads
a program and keeps its clock, and that hardware/lumo-8052.h joins the
HDMI-CEC wire to the core's port and to interrupt vector 0x4b. sim/machine.py
starts the controller as for a TV. Nothing else runs, no main processor and
no TV firmware.

The check needs the CPU engines of the present hardware sources (make
engines) and is skipped without them. It takes about two seconds, because the
controller keeps real time, and ends with proof that its processes are gone.
"""

import contextlib
import os
from pathlib import Path
import select
import shutil
import time
import unittest

from sim import engine_build, engines, machine, profile, sx7_controller as controller
from sim import sx7a_cables as cables, sx7a_cec as cec
from sim.board import Board

# Address, code, instruction, remark. A timer count of the 8052 is 12 clocks,
# so 1200 machine cycles are 0.1 ms at the 144 MHz of hardware/lumo-clock.h.
PROGRAM = """
0000 02 00 60   LJMP start

004b 05 30      INC edges           The wire's interrupt. Count the edge and
004d 63 f3 80   XRL 0f3h,#80h       ask for the opposite level next.
0050 32         RETI

0060 75 80 78   MOV P0,#78h         start: a low latch, but no driver yet
0063 75 30 00   MOV edges,#0
0066 75 20 00   MOV answers,#0
0069 75 f3 80   MOV 0f3h,#80h       request while the wire is low
006c 75 e8 08   MOV 0e8h,#8         enable the wire's interrupt
006f 75 a8 80   MOV IE,#80h
0072 e5 30      MOV A,edges         Two polls and two announcements have
0074 b4 f8 fb   CJNE A,#248,$-2     2 x 11 + 2 x 51 pulses.
0077 75 e8 00   MOV 0e8h,#0         not the edges of our own messages
007a 74 c8      MOV A,#200          20 ms of silence
007c 12 00 f4   LCALL wait
007f 12 00 c0   LCALL begin         Poll address 3, which nobody has.
0082 74 03      MOV A,#03h
0084 d2 d5      SETB F0
0086 12 00 c7   LCALL block
0089 92 00      MOV answers.0,C
008b 74 c8      MOV A,#200
008d 12 00 f4   LCALL wait
0090 12 00 c0   LCALL begin         Ask address 4 for its physical address.
0093 74 04      MOV A,#04h
0095 c2 d5      CLR F0
0097 12 00 c7   LCALL block
009a 92 01      MOV answers.1,C
009c 74 83      MOV A,#83h
009e d2 d5      SETB F0
00a0 12 00 c7   LCALL block
00a3 92 02      MOV answers.2,C
00a5 75 e8 08   MOV 0e8h,#8
00a8 e5 30      MOV A,edges         The reply has 51 pulses more.
00aa b4 5e fb   CJNE A,#94,$-2
00ad 74 c8      MOV A,#200          Its last bit is not over yet, and the
00af 12 00 f4   LCALL wait          host's report comes after that.
00b2 90 f8 00   MOV DPTR,#0f800h    Answer through the mailbox.
00b5 e5 20      MOV A,answers
00b7 f0         MOVX @DPTR,A
00b8 a3         INC DPTR
00b9 74 52      MOV A,#52h
00bb f0         MOVX @DPTR,A
00bc 80 fe      SJMP $

00c0 78 25      MOV R0,#37          begin: the start bit
00c2 79 04      MOV R1,#4
00c4 02 00 e2   LJMP pulse

00c7 fa         MOV R2,A            block: A, the end mark F0 and the answer
00c8 7b 08      MOV R3,#8
00ca ea         MOV A,R2
00cb 33         RLC A
00cc fa         MOV R2,A
00cd 12 00 d8   LCALL bit
00d0 db f8      DJNZ R3,$-6
00d2 a2 d5      MOV C,F0
00d4 12 00 d8   LCALL bit
00d7 d3         SETB C
00d8 78 0f      MOV R0,#15          bit: C, and then the wire's level in C
00da 79 05      MOV R1,#5
00dc 50 04      JNC pulse
00de 78 06      MOV R0,#6
00e0 79 0e      MOV R1,#14
00e2 43 d2 80   ORL 0d2h,#80h       pulse: drive the low latch for R0,
00e5 e8         MOV A,R0
00e6 12 00 f4   LCALL wait
00e9 53 d2 7f   ANL 0d2h,#7fh       release the wire, sample it 0.4 ms later
00ec 74 04      MOV A,#4
00ee 12 00 f4   LCALL wait
00f1 a2 87      MOV C,P0.7
00f3 e9         MOV A,R1            and finish with R1.
00f4 7d 03      MOV R5,#3           wait: A times 0.1 ms
00f6 7e c6      MOV R6,#198
00f8 de fe      DJNZ R6,$
00fa dd fa      DJNZ R5,$-4
00fc d5 e0 f5   DJNZ ACC,wait
00ff 22         RET
"""
SECONDS = 20  # far above the two that it takes, for a busy computer


def assemble(listing):
    code = bytearray()
    for line in filter(None, listing.splitlines()):
        address, part = int(line[:4], 16), bytes.fromhex(line[5:13])
        if address < len(code):
            raise ValueError(f"Overlapping code at {address:#06x}")
        code += bytes(address - len(code)) + part
    return bytes(code)


def programs():
    """The engines, or a reason to skip when they do not belong to these sources."""
    if not shutil.which("bwrap"):
        raise unittest.SkipTest("Needs bubblewrap")
    try:
        build = engine_build.inspect(engine_build.target_folder(profile.PROJECT))
    except (OSError, ValueError) as exc:
        raise unittest.SkipTest(f"Needs the CPU engines. {exc}") from exc
    if not build or build[0] != engine_build.inputs(profile.PROJECT):
        raise unittest.SkipTest("Needs the CPU engines of these sources. Run make engines.")
    return engines.load()


class Controller(machine.Machine):
    """A TV of which only the always-on controller runs."""

    def __init__(self, stack, binaries, code, connections):
        self.programs = binaries
        self.tasks, self.power = {}, (0, 0)
        Board.__init__(self, stack, connections)
        # The main processor would leave the program and its length here.
        os.pwrite(self.link, code, controller.HEADER.size)
        os.pwrite(self.link, controller.COUNTERS.pack(1, len(code), *bytes(6)), 0)

    def mailbox(self):
        """The 16 bytes from the controller to the main processor."""
        return controller.HEADER.unpack(os.pread(self.link, controller.HEADER.size, 0))[-1]

    def cec(self):
        return self.cables.status(self.video, self.bus, self.display, self.link)["cec"]


def family(pid):
    """A process and everything below it."""
    children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
    return [pid, *(each for child in children for each in family(int(child)))]


class Wire(unittest.TestCase):
    def test_a_program_finds_and_asks_a_device(self):
        binaries = programs()
        plugs = cables.Cables((0, 0, 0, 0, 1, 0, 0, 0, 0), cec=(0, 0, 0, 0, cec.PLAYER))
        with contextlib.ExitStack() as stack:
            tv = Controller(stack, binaries, assemble(PROGRAM), plugs)
            limit = time.monotonic() + SECONDS
            while tv.mailbox()[1] != 0x52:
                self.assertLess(time.monotonic(), limit, f"The program is still waiting. {tv.cec()}")
                tv.advance(time.monotonic_ns() - tv.started)
                time.sleep(.01)
            # Nobody pulled the wire low for address 3. The player did for
            # both blocks of the question.
            self.assertEqual(tv.mailbox()[0], 0b001)
            report = tv.cec()
            processes = family(tv.tasks["mcu"].pid)
            self.assertEqual(Path(f"/proc/{processes[-1]}/comm").read_text(), "simulator\n")
            handles = [os.pidfd_open(pid) for pid in processes]
            for handle in handles:
                self.addCleanup(os.close, handle)
        self.assertTrue(all(select.select([handle], [], [], 0)[0] for handle in handles), "A process is left.")
        self.assertEqual(report.devices[4][:3], (cec.PLAYER, 4, cec.ON))
        self.assertEqual([message.data.hex(" ") for message in report.log],
                         ["4f 84 50 00 04", "4f 87 02 4c 55", "04 83", "4f 84 50 00 04"])
        self.assertTrue(all(message.accepted for message in report.log))
        self.assertEqual((report.polls, report.errors, report.lost, report.failed), (3, 0, 0, 0))


if __name__ == "__main__":
    unittest.main()
