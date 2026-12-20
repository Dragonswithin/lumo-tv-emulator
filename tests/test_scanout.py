# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate register tables and pixels in sparse, anonymous board memory."""

import os
import struct
import unittest
from unittest.mock import patch

from sim import board_monitor, media, sx7_controller as controller, sx7_display as display, sx7b_display as planes


class ScanoutMemory(unittest.TestCase):
    def setUp(self):
        self.bus = self.enterContext(media.trial_disk("sx7io", 256 << 20))
        self.ram = self.enterContext(media.trial_disk("sx7ram", 1024 << 20))
        self.video = self.enterContext(media.trial_disk("sx7video", 1 << 20))

    def table(self, register, address, *, startup=False, direct_4k=False):
        w = [0] * 23
        w[0], w[1] = (3840 << 16, 2160 << 16) if direct_4k else (1920 << 16, 1080 << 16)
        if startup:
            w[0], w[1] = 960 << 16 | 1696, 540 << 16 | 822
        elif register == display.PLANE + 0x800:
            w[0] |= 256
            w[1] |= 12
        w[2] = 0xc0000000 | address >> 4
        w[4] = w[18] = 0x00780078 if startup else 0x01e001e0
        w[8] = 0x800017
        w[12] = 480 << 16 | 270 if startup else 1920 << 16 | 1080
        w[20], w[21] = w[:2]
        w[22] = address >> 4
        os.pwrite(self.bus, struct.pack("<23I", *w), register)

    def switches(self, primary, secondary):
        os.pwrite(self.video, struct.pack("<II", primary, secondary), 0)


class Scanout(ScanoutMemory):
    def test_monitor_counts_passes_and_rejections_separately(self):
        os.pwrite(self.video, struct.pack("<II", 7 << 2 | 2, 3 << 2 | 1), 0)
        os.pwrite(self.video, struct.pack("<17I", 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 8, 0, 0, 0, 0, 0, 9), 0x6300)
        os.pwrite(self.video, struct.pack("<2I", 44, 2), 0x6300 + 17 * 4)
        self.assertEqual(planes.graphics_activity(self.video), {
            "blits": 44, "blit_rejections": 2,
            "flips": (7, 3), "clears": 1, "passes": 2, "rectangles": 3, "triangles": 4,
            "combined": 5, "programs": 6, "rejected": {"MMU": 7, "shader": 8, "writeback": 9},
        })

    def test_panel_report_uses_only_counters(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        os.pwrite(link, struct.pack("=2I", 1275, 33), controller.PANEL)
        os.pwrite(self.video, struct.pack("<5I", 18, 11, 45, 1123, 6), 0)
        os.pwrite(self.video, struct.pack("<8I", 72, 9, 3, 18, 59, 5, 4, (13 << 8) | 2),
                  planes.FRCX_COUNT)
        os.pwrite(self.video, b"private", planes.FRCX_COUNT + 32)
        sockets = dict(cables=dict(route="main"), screen_off=False)
        data = dict(sockets=sockets, panel=board_monitor.panel_activity(self.video, link))
        lines = board_monitor.describe("panel", data, ())
        for text in ("Primary       Page 2", "Overlay       Startup", "Commands      72",
                     "Cover count   13", "Video cover   Black", "Bytes         1,123",
                     "Reads         1,275", "Writes        33", "Rejected      5", "Malformed     3",
                     "Input path    Receiver", "HDMI routed   —"):
            self.assertIn(text, lines)
        self.assertNotIn("private", "\n".join(lines))
        self.assertIsNone(data["panel"].activity)
        os.pwrite(self.video, struct.pack("<4s6I", b"FRC1", 6, 7, 8, 9, 10, 11), planes.FRCX_SCREEN + 4)
        data["panel"] = board_monitor.panel_activity(self.video, link)
        self.assertEqual(data["panel"].activity, (6, 7, 8, 9, 10, 11))
        lines = board_monitor.describe("panel", data, ())
        self.assertIn("Placeholders  9", lines)
        self.assertIn("HDMI 5 requests 7", lines)
        self.assertIn("Timing reads  10", lines)
        self.assertIn("Signal reads  11", lines)
        sockets["cables"].update(receiver=dict(port=1, sampled=True), converter=dict(port=5, sampled=True))
        for route, heading in (("main", "HDMI 1 · Receiver"), ("converter", "HDMI 5 · Converter")):
            sockets["cables"]["route"] = route
            sockets["screen_off"] = route == "converter"
            capture = board_monitor.describe("capture", data, ())
            self.assertEqual(capture[:4], [heading, "Selected · timing read", "Video cover   Black",
                                          "No HDMI picture"])
            self.assertEqual(capture.count("Sampled · no panel route"), 1)
            self.assertEqual("Screen off" in capture, sockets["screen_off"])
            self.assertNotIn("Routed to panel", capture)
        data["panel"] = data["panel"]._replace(cover=0xff)
        self.assertIn("Video cover   Other", board_monitor.describe("panel", data, ()))
        self.assertEqual(board_monitor.describe("panel", dict(standby=True), ()), ["Standby · panel off"])
        with self.assertRaisesRegex(ValueError, "Incomplete panel"):
            short = self.enterContext(media.trial_disk("sx7video", planes.FRCX_COVER + 3))
            board_monitor.panel_activity(short, link)

    def test_status_requires_visible_pixels(self):
        clear = b"\xff\xff\xff\x00"
        visible = b"\x00\x00\x00\x01"
        self.assertEqual(planes.layer_status(None, None), "No graphics selected")
        self.assertEqual(planes.layer_status(clear, clear), "Transparent graphics")
        self.assertEqual(planes.layer_status(visible, clear), "Primary graphics")
        self.assertEqual(planes.layer_status(clear, visible), "Graphics overlay")
        startup = bytes(planes.STARTUP_BYTES - 4) + visible
        self.assertEqual(planes.layer_status(visible, startup), "Startup layer")

    def test_full_black_page_hides_the_input(self):
        black = b"\0\0\0\xff" * (display.SIZE // 4)
        clear = bytes(display.SIZE)
        startup = black[:planes.STARTUP_BYTES]
        self.assertEqual(planes.layer_status(clear, black), "Black overlay")
        self.assertEqual(planes.layer_status(black, clear), "Black primary")
        self.assertEqual(planes.layer_status(black, black), "Black overlay")
        self.assertEqual(planes.layer_status(black, startup), "Startup layer")
        # A single nonblack or nonopaque pixel anywhere rules out the label.
        for position in (0, len(planes.BLACK_ROWS) + 2, -1):
            partial = bytearray(black)
            partial[position] ^= 1
            self.assertEqual(planes.layer_status(black, bytes(partial)), "Graphics overlay")
            self.assertEqual(planes.layer_status(bytes(partial), None), "Primary graphics")

    def test_converter_cover_and_screen_power_are_independent(self):
        def output():
            return planes.converter_output(self.video)

        self.assertEqual(output(), (False, None))
        for index, color in enumerate((None, "#000000", "#ffffff", "#ff0000",
                                       "#00ff00", "#0000ff", None), start=1):
            os.pwrite(self.video, struct.pack("<I", index | 0x123400), 12288 + 28)
            self.assertEqual(output(), (False, color))
            os.pwrite(self.video, struct.pack("<I", 1), 13088)
            self.assertEqual(output(), (True, color))
            os.pwrite(self.video, bytes(4), 13088)
        with patch.object(os, "pread", return_value=b""):
            with self.assertRaises(ValueError):
                output()

    def startup(self):
        self.table(display.PLANE + 0x800, planes.STARTUP_OFFSET, startup=True)
        os.pwrite(self.ram, b"header".ljust(16) + b"\x11\x22\x33\xff", planes.SX7A_LOGO_AREA)
        self.switches(0, 7)

    def test_startup_uses_only_selected_pixels(self):
        self.assertEqual(planes.stable_layers(self), (None, None))
        self.startup()
        primary, overlay = planes.stable_layers(self)
        self.assertIsNone(primary)
        self.assertEqual(overlay[:4], b"\x11\x22\x33\xff")
        self.assertEqual(len(overlay), 480 * 270 * 4)
        for offset in (0, 4, 8, 0x10, 0x20, 0x30, 0x58):
            with self.subTest(offset=offset):
                at = display.PLANE + 0x800 + offset
                original = os.pread(self.bus, 4, at)
                os.pwrite(self.bus, bytes(4), at)
                self.assertIsNone(planes.stable_layers(self))
                os.pwrite(self.bus, original, at)
        self.switches(0, 8)
        self.assertEqual(planes.stable_layers(self), (None, None))

    def test_direct_uses_only_the_enabled_path(self):
        a, b = planes.SX7A_BUFFERS
        self.switches(5, 0)
        os.pwrite(self.ram, b"slot", a)
        for is_4k in (True, False):
            self.table(display.PLANE, a, direct_4k=is_4k)
            self.assertEqual(planes.stable_layers(self)[0][:4], b"slot")
        self.table(planes.SX7A_OSD, b)
        self.assertIsNone(planes.stable_layers(self))
        self.switches(10, 0)
        os.pwrite(self.ram, b"next", b)
        self.assertEqual(planes.stable_layers(self)[0][:4], b"next")

    def test_flip_between_layers_retries_instead_of_mixing_frames(self):
        self.startup()
        self.table(planes.SX7A_OSD, planes.SX7A_BUFFERS[0])
        self.switches(5, 7)
        original = planes._startup

        def change_primary(guest, *args):
            self.switches(9, 7)
            return original(guest, *args)

        with patch.object(planes, "_startup", change_primary):
            self.assertIsNone(planes.stable_layers(self))
        first, second = planes.stable_layers(self)
        self.assertEqual((len(first), len(second)), (display.SIZE, planes.STARTUP_BYTES))

    def test_read_only_mapping_follows_in_place_redraws_and_reset(self):
        self.scanout_pages = self.enterContext(planes.scanout_map(self.ram))
        with self.assertRaises(TypeError):
            self.scanout_pages[0] = 0
        self.startup()
        primary = planes.SX7A_BUFFERS[0]
        self.table(display.PLANE, primary, direct_4k=True)
        self.switches(5, 7)
        old = planes.stable_layers(self)
        same = planes.stable_layers(self, old)
        self.assertIs(old[0], same[0])
        self.assertIs(old[1], same[1])
        os.pwrite(self.ram, b"last", primary + display.SIZE - 4)
        os.pwrite(self.ram, b"next", planes.STARTUP_OFFSET)
        new = planes.stable_layers(self, old)
        self.assertEqual((new[0][-4:], new[1][:4]), (b"last", b"next"))
        self.assertNotEqual(old, new)
        media.erase(self.ram, "sx7ram", 1024 << 20)
        blank = planes.stable_layers(self, new)
        self.assertEqual((blank[0][-4:], blank[1][:4]), (bytes(4), bytes(4)))
        self.assertEqual(new[0][-4:], b"last")

    def test_recheck_in_place_write_during_frame_read(self):
        pages = self.enterContext(planes.scanout_map(self.ram))
        addr = planes.SX7A_BUFFERS[0]
        self.table(planes.SX7A_OSD, addr)
        self.switches(5, 0)
        self.scanout_pages = pages
        previous = planes.stable_layers(self)

        class ChangeOnFirstRead:
            def __len__(self):
                return len(pages)

            def find(inner, *args):
                answer = pages.find(*args)
                os.pwrite(self.ram, b"late", addr)
                return answer

        self.scanout_pages = ChangeOnFirstRead()
        self.assertIsNone(planes.stable_layers(self, previous))
        self.scanout_pages = pages
        self.assertEqual(planes.stable_layers(self, previous)[0][:4], b"late")

    def test_full_overlay_needs_the_acknowledged_address(self):
        page = 0x2a000000
        self.table(display.PLANE + 0x800, page)
        self.switches(0, 5)
        self.assertIsNone(planes.stable_layers(self))
        os.pwrite(self.video, struct.pack("<I", page), planes.SX7A_LATCHED_OVERLAY)
        os.pwrite(self.ram, b"layer", page)
        self.assertEqual(planes.stable_layers(self)[1][:5], b"layer")
