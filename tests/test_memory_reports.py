# SPDX-License-Identifier: GPL-2.0-or-later
"""The board monitor's Memory topic, the GPU's time and the speed of the ARM cores.

Write the host-only reports of hardware/lumo-pman.h, lumo-uncached.h,
lumo-ledger.h, lumo-gpu-time.h and lumo-core-speed.h into an anonymous page and check what the
readers in sim/ take from them and how the topics and the overview word it.
Engines from before a report leave zeros, which must not become a finding.
"""
import os
import struct
import unittest

from sim import board_monitor, core_speed, media, process, sx7a_ledger as ledger, sx7a_pman as pman, sx7a_registers, sx7b_display as display


class MemoryReportsTest(unittest.TestCase):
    def setUp(self):
        self.video = self.enterContext(media.trial_disk("sx7video", 1 << 20))

    def put(self, offset, *words, code="I"):
        os.pwrite(self.video, struct.pack(f"<{len(words)}{code}", *words), offset)

    def topic(self):
        return "\n".join(board_monitor.describe("memory", dict(
            guard=pman.read(self.video), uncached=pman.uncached(self.video), ledger=ledger.read(self.video)), ()))

    def test_older_engines(self):
        self.assertIsNone(pman.read(self.video))
        self.assertIsNone(ledger.read(self.video))
        self.assertIsNone(pman.short(None))
        self.assertEqual(ledger.summary(None), [])
        self.assertEqual(self.topic().count("No report from these engines"), 2)

    def test_quiet_board(self):
        self.put(pman.PAGE, pman.MAGIC)
        self.put(ledger.PAGE, ledger.MAGIC)
        text = self.topic()
        self.assertIn("No access stopped", text)
        self.assertIn("None without memory or registers", text)
        self.assertNotIn("Uncached", text)

    def test_guard(self):
        self.put(pman.PAGE, pman.MAGIC, 1, 0, 2, 2, 3)
        self.put(pman.PAGE + 4 * (16 + 3), 64)
        self.put(pman.PAGE + 4 * (16 + 9), 1)
        self.put(pman.PAGE + pman.HEAD.size, 3 | 1 << 8 | 0x1000 | 0x110 << 16, 0x11000000, 0x110007E0, 64, 1 << 13,
                 0xC0123456, 1500, 2250, 9 | 0x2 << 16, 0x2FF0E0, 0x2FF0E0, 1, 1, 0, 3000, 3000)
        guard = pman.read(self.video)
        self.assertEqual(guard.counts, {3: 64, 9: 1})
        self.assertEqual((guard.rows[0].fill, guard.rows[1].kind, guard.lost), (True, "write", 3))
        self.assertEqual(pman.short(guard), "Guard       65 accesses stopped · Memory")
        text = self.topic()
        for line in ("ARM · 64 × read for a cached write", "0x11000000 to 0x110007e0", "Program     0xc0123456",
                     "video decoders · 1 × write", "3 more accesses in other places"):
            self.assertIn(line, text)
        self.put(pman.PAGE + 12, 3)  # a change under way never settles
        self.assertIsNone(pman.read(self.video))

    def test_core_speed(self):
        self.assertIsNone(core_speed.read(self.video))
        self.assertEqual(core_speed.describe(None), [])
        core_speed.set_limit(self.video, "tv")
        self.assertEqual(core_speed.read(self.video), (0, 0, 0.0))
        for core, words in enumerate(((1000, 3 * 10**9, 250), (0, 0, 0), (0, 0, 0), (1000, 10**9, 250))):
            self.put(core_speed.PAGE + 8 + 32 * core, *words, code="Q")
        counted = core_speed.read(self.video)
        self.assertEqual(counted, (8_000_000, 4 * 10**9, 0.25))
        text = "\n".join(core_speed.describe(counted))
        for part in ("About the TV's", "8 million instructions, waited 4.0 s", "25% of the work"):
            self.assertIn(part, text)
        with self.assertRaises(ValueError):
            core_speed.set_limit(self.video, "slow")
        core_speed.set_limit(self.video, "full")
        self.assertIsNone(core_speed.read(self.video))

    def test_uncached(self):
        self.put(pman.UNCACHED + 8 * (18 + 12 + 3), 1000, 8000, 143000, code="Q")  # core 1, ordered, stores
        self.assertEqual(pman.uncached(self.video)["strongly ordered", "stores"], (1000, 8000, 143000))
        self.assertIn("Strongly ordered stores", self.topic())

    def test_ledger(self):
        known = min(sx7a_registers.STOCK_BLOCKS)
        rows = [(1 | 3 << 8, 0x60000000, 0x60000000, 2, 2, 0xBB74570, 5, 5),
                (1 | 4 << 8, 0xC0000100, 0xC0000104, 0, 7, 0x8BC00010, 900, 950),
                (1 | 31 << 8, 0xE0000000, 0xE0000000, 1, 0, 0, 910, 910),
                (2 | 3 << 8, known, known + 4, 100, 50, 0xC0001000, 1, 0),
                (2 | 3 << 8, 0xFCFFFF00, 0xFCFFFF10, 0, 3, 0x7654, 2000, 0),
                (3 | 9 << 8, 1, 0x1C, 4, 0, 0, 3000, 3100),
                (4 | 3 << 8, 0xF1041100, 0xF1041100, 2, 0, 0xB6F00010, 4000, 4000),
                (5 | 3 << 8, 0xF9303000, 0xF9303010, 0, 6, 0x00012344, 4500, 4600),
                (3 | 3 << 8, 10, 0x8060, 1, 0, 0, 5000, 5000)]
        self.put(ledger.PAGE, ledger.MAGIC, 0, len(rows), 9)
        self.put(ledger.PAGE + ledger.HEAD.size, *(word for row in rows for word in row))
        found = ledger.read(self.video)
        self.assertEqual([row.first for row in found.nothing], [0xC0000104, 0xE0000000])
        self.assertEqual([row.place for row in found.foreign], [0xFCFFFF00])
        self.assertEqual(ledger.summary(found), ["No address  8 accesses · Memory", "Secure only 2 accesses refused · Memory",
                                                 "Wrong map   1 register blocks · Memory",
                                                 "Registers   1 unknown blocks · Memory",
                                                 "Engines     5 refusals · Memory"])
        text = self.topic()
        for line in ("0xc0000104 · display processor · 0 read, 7 written", "0xe0000000 · a device · 1 read, 0 written",
                     "Registers     2 blocks used by the ARM", "0xfcffff10 · ARM · 0 read, 3 written",
                     "0xf1041100 · ARM · 2 read, 0 written", "0xf9303010 · ARM · 0 read, 6 written",
                     "1 × stops of a media processor, which goes on here", "run bits 0x8060 at 5.000 s", "4 × stream format without a decoder", "configuration 0x1c at 3.000 s", "9 more events"):
            self.assertIn(line, text)
        self.assertNotIn("0x60000000", text)

    def test_known_registers(self):
        blocks = sx7a_registers.STOCK_BLOCKS
        self.assertTrue(all(0xF0000000 <= block < 1 << 32 and not block & 255 for block in blocks))
        self.assertIn(0xF500EE00, blocks)  # clocks and resets
        self.assertTrue(sx7a_registers.PROBES.isdisjoint(blocks))

    def test_warnings(self):
        kept = process.Warnings()
        kept.feed("arm", b"guest text\nqemu-system-arm: warning: Unsupported SX7 2D com")
        kept.feed("av", b"qemu-system-mipsel: warning: Other\n")
        kept.feed("arm", b"mand\nqemu-system-arm: warning: Unsupported SX7 2D command\n")
        self.assertEqual(kept.counts, {("av", "Other"): 1, ("arm", "Unsupported SX7 2D command"): 2})
        for i in range(100):
            kept.feed("arm", b"x: warning: %d%s\n" % (i, b"y" * 500))
        self.assertEqual(len(kept.counts), kept.LIMIT)
        self.assertEqual(max(len(text) for _, text in kept.counts), kept.WIDTH)
        self.assertIn("2 × arm · Unsupported SX7 2D command", board_monitor.describe("memory", dict(warnings=kept.counts), ()))

    def test_gpu_time(self):
        self.assertNotIn("Time on the TV, estimated", board_monitor.describe("gpu", dict(
            graphics=display.graphics_activity(self.video)), ()))
        self.put(0x92000, 10, 40_000_000, 8, 39_000_000, 15_200_000, 0, 900, code="Q")
        lines = board_monitor.describe("gpu", dict(graphics=display.graphics_activity(self.video)), ())
        self.assertIn("Longest        15.20 ms", lines)
        self.assertFalse([line for line in lines if line.startswith("Late here")])
        self.put(0x92000 + 8 * 5, 3, 51_000_000, code="Q")
        lines = board_monitor.describe("gpu", dict(graphics=display.graphics_activity(self.video)), ())
        self.assertIn("Late here      3, up to 51 ms", lines)


if __name__ == "__main__":
    unittest.main()
