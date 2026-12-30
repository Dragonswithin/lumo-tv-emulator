# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate register tables and pixels in sparse, anonymous board memory."""

import os
import struct
import unittest
from unittest.mock import patch

from sim import board_counters, board_monitor, media, sx7_controller as controller
from sim import sx7_display as display, sx7b_display as planes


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
    def test_converter_osd_is_a_versioned_request_report(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        report = board_counters.OSD_REPORT
        pos = board_counters.OSD_OFFSET
        self.assertIsNone(board_counters.converter_osd(self.video))
        fields = [7, b"OSD1", 1, 1, 2, 3214, 5501, 1, 3, 1, 7]
        raw = report.pack(*fields)
        for index, invalid in ((0, 6), (1, b"OSD2"), (2, 3), (7, 12), (8, 4), (-1, 8)):
            changed = fields.copy()
            changed[index] = invalid
            os.pwrite(self.video, report.pack(*changed), pos)
            self.assertIsNone(board_counters.converter_osd(self.video))
        for reads in ((raw[:-1],), (raw, bytes(4))):
            with patch.object(os, "pread", side_effect=reads):
                self.assertIsNone(board_counters.converter_osd(self.video))
        os.pwrite(self.video, raw, pos)
        panel = board_counters.panel_activity(self.video, link)
        self.assertEqual(panel.osd, board_counters.ConverterOSD(False, 1, 2, 3214, 5501, 0, 3, 1))
        data = dict(panel=panel, sockets=dict(cables=dict(route="main"), screen_off=False))
        lines = board_monitor.describe("panel", data, ())
        for line in ("Plane        Off", "Last source  0", "Source calls 3", "Last off     5.501 s ARM",
                     "Last on      3.214 s ARM", "Blank calls  1"):
            self.assertIn(line, lines)
        # A source request without a recognized selector has no known value.
        fields[7] = 0
        os.pwrite(self.video, report.pack(*fields), pos)
        self.assertIsNone(board_counters.converter_osd(self.video).source)

    def test_panel_power_and_a_cut_with_the_panel_on(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        data = dict(panel=board_counters.panel_activity(self.video, link),
                    sockets=dict(cables=dict(route="main"), screen_off=False))
        warning = "Power was cut with the panel on"
        for word, cut, power, lamps in ((0, False, "On", "—"), (50 << 8, True, "On", "50 Hz"),
                                        (2 << 16 | 60 << 8 | 3, True, "Off", "60 Hz")):
            os.pwrite(self.video, struct.pack("<I", word), board_counters.PANEL_OFFSET)
            data |= dict(panel_power=board_counters.panel_power(self.video), power_cut=cut)
            lines = board_monitor.describe("panel", data, ())
            self.assertIn(f"Panel power   {power}", lines)
            self.assertIn(f"Lamps set for {lamps}", lines)
            self.assertEqual(warning in lines, cut and power == "On")
        self.assertIn("Converter     Held in reset", lines)
        self.assertIn("Resets        2", lines)

    def test_lanes_to_the_converter(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        data = dict(panel=board_counters.panel_activity(self.video, link),
                    sockets=dict(cables=dict(route="main"), screen_off=False))
        # Lanes, 0x80 for not measured, and the needed number in the next byte.
        for word, fault, line in (
                (0x0800, "", "Not named"), (0x0808, "", "8"), (0x0002, "", "2"), (0x0088, "", "8"),
                (0x0802, "uses 2 lanes to the converter instead of 8", "2, 8 needed"),
                (0x0882, "uses 2 lanes to the converter instead of 8", "2, 8 needed"),
                (0x0888, "has not let the converter measure its 8 lanes", "8, not measured since the change")):
            with self.subTest(word=hex(word)):
                os.pwrite(self.video, struct.pack("<I", 3 << 16 | word), board_counters.LINE_OFFSET)
                found = board_counters.converter_line(self.video)
                self.assertEqual((found.wrong, bool(found.fault), found.flash_writes), (bool(fault), bool(fault), 3))
                self.assertIn(fault, found.fault)
                self.assertIn(f"Lanes         {line}", board_monitor.describe("panel", data | dict(converter_line=found), ()))

    def test_monitor_counts_passes_and_rejections_separately(self):
        os.pwrite(self.video, struct.pack("<II", 7 << 2 | 2, 3 << 2 | 1), 0)
        os.pwrite(self.video, struct.pack("<17I", 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 8, 0, 0, 0, 0, 0, 9), 0x6300)
        os.pwrite(self.video, struct.pack("<2I", 44, 2), 0x6300 + 17 * 4)
        os.pwrite(self.video, struct.pack("<2Q", 1 << 33, 24883200), 0x6350)
        gpu = planes.graphics_activity(self.video)
        self.assertEqual(gpu, {
            "blits": 44, "blit_rejections": 2,
            "gpu_write_bytes": 1 << 33, "blit_bytes": 24883200,
            "flips": (7, 3), "clears": 1, "passes": 2, "rectangles": 3, "triangles": 4,
            "combined": 5, "programs": 6, "rejected": {"MMU": 7, "shader": 8, "writeback": 9},
            "gpu_jobs": 0, "gpu_ns": 0, "gpu_longest_ns": 0, "gpu_late": 0, "gpu_late_ns": 0,
        })
        lines = board_monitor.describe("gpu", {"graphics": gpu}, ())
        self.assertIn("GPU writes     8,589,934,592 B", lines)
        self.assertIn("2D traffic     24,883,200 B estimated", lines)

    def test_panel_report_uses_only_counters(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        os.pwrite(link, struct.pack("=2I", 1275, 33), controller.PANEL)
        os.pwrite(self.video, struct.pack("<5I", 18, 11, 45, 1123, 6), 0)
        os.pwrite(self.video, struct.pack("<8I", 72, 9, 3, 18, 59, 5, 4, (13 << 8) | 2),
                  planes.FRCX_COUNT)
        os.pwrite(self.video, b"private", planes.FRCX_COUNT + 32)
        sockets = dict(cables=dict(route="main"), screen_off=False)
        data = dict(sockets=sockets, panel=board_counters.panel_activity(self.video, link))
        lines = board_monitor.describe("panel", data, ())
        for text in ("Primary       Page 2", "Overlay       Startup", "Commands      72",
                     "Cover count   13", "Video cover   Black", "Bytes         1,123",
                     "Reads         1,275", "Writes        33", "Rejected      5", "Malformed     3",
                     "Input path    Receiver", "HDMI routed   —"):
            self.assertIn(text, lines)
        self.assertNotIn("private", "\n".join(lines))
        scaled = data | {"panel": data["panel"]._replace(overlay=planes.HD_SLOT)}
        self.assertIn("Overlay       Dynamic 720p", board_monitor.describe("panel", scaled, ()))
        self.assertIsNone(data["panel"].activity)
        os.pwrite(self.video, struct.pack("<4s6I", b"FRC1", 6, 7, 8, 9, 10, 11), planes.FRCX_SCREEN + 4)
        data["panel"] = board_counters.panel_activity(self.video, link)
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
        # An old clear is still reported during a main receiver retune.
        # HDMI 5 can follow a new timing read with the cover left clear.
        data["panel"] = data["panel"]._replace(cover=13 << 8 | 1)
        note = "Model requires a fresh clear"
        for route, off, active, expected in (("main", False, None, True), ("main", True, None, False),
                                             ("main", False, 1, False), ("converter", False, None, False)):
            sockets["cables"].update(route=route, active=active)
            sockets["screen_off"] = off
            self.assertEqual(note in board_monitor.describe("capture", data, ()), expected)
        data["panel"] = data["panel"]._replace(cover=0xff)
        self.assertIn("Video cover   Other", board_monitor.describe("panel", data, ()))
        self.assertEqual(board_monitor.describe("panel", dict(standby=True), ()), ["Standby · panel off"])
        with self.assertRaisesRegex(ValueError, "Incomplete panel"):
            short = self.enterContext(media.trial_disk("sx7video", planes.FRCX_COVER + 3))
            board_counters.panel_activity(short, link)

    def test_status_requires_visible_pixels(self):
        clear = b"\xff\xff\xff\x00"
        visible = b"\x00\x00\x00\x01"
        self.assertEqual(planes.layer_status(None, None), "No graphics selected")
        self.assertEqual(planes.layer_status(clear, clear), "Transparent graphics")
        self.assertEqual(planes.layer_status(visible, clear), "Primary graphics")
        self.assertEqual(planes.layer_status(clear, visible), "Graphics overlay")
        startup = bytes(planes.STARTUP_BYTES - 4) + visible
        self.assertEqual(planes.layer_status(clear, startup), "Startup layer")
        # The converter adds the primary above the main picture. On the
        # direct path the overlay is the upper of the two.
        self.assertEqual(planes.layer_status(visible, startup), "Primary graphics")
        self.assertEqual(planes.layer_status(visible, startup, direct=True), "Startup layer")

    def test_full_black_page_hides_the_layers_below(self):
        black = b"\0\0\0\xff" * (display.SIZE // 4)
        clear = bytes(display.SIZE)
        startup = black[:planes.STARTUP_BYTES]
        for direct in (False, True):
            self.assertEqual(planes.layer_status(clear, black, direct=direct), "Black overlay")
            self.assertEqual(planes.layer_status(black, clear, direct=direct), "Black primary")
        self.assertEqual(planes.layer_status(black, black), "Black primary")
        self.assertEqual(planes.layer_status(black, startup), "Black primary")
        self.assertEqual(planes.layer_status(black, black, direct=True), "Black overlay")
        self.assertEqual(planes.layer_status(black, startup, direct=True), "Startup layer")
        # A single nonblack or nonopaque pixel anywhere rules out the label.
        for position in (0, len(planes.BLACK_ROWS) + 2, -1):
            partial = bytearray(black)
            partial[position] ^= 1
            self.assertEqual(planes.layer_status(black, bytes(partial), direct=True), "Graphics overlay")
            self.assertEqual(planes.layer_status(clear, bytes(partial)), "Graphics overlay")
            self.assertEqual(planes.layer_status(bytes(partial), None), "Primary graphics")
            # The label still says that the black overlay hides the input.
            self.assertEqual(planes.layer_status(bytes(partial), black), "Black overlay")

    def test_converter_cover_and_screen_power_are_independent(self):
        def output():
            return planes.converter_output(self.video)

        self.assertEqual(output(), (False, None, False))
        for index, color in enumerate((None, "#000000", "#ffffff", "#ff0000",
                                       "#00ff00", "#0000ff", None), start=1):
            os.pwrite(self.video, struct.pack("<I", index | 0x123400), 12288 + 28)
            self.assertEqual(output(), (False, color, False))
            os.pwrite(self.video, struct.pack("<I", 1), 13088)
            self.assertEqual(output(), (True, color, False))
            os.pwrite(self.video, struct.pack("<I", planes.MAIN_LOST), planes.FRCX_SCREEN)
            self.assertEqual(output(), (False, "#000000", True))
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
        # A 2160p input scales the same page to twice the size. Both
        # copies of the target must agree, and the origin stays.
        for index, word in ((0, 3840 << 16 | 256), (1, 2160 << 16 | 12)):
            for copy in (index, index + 20):
                self.assertEqual(planes.stable_layers(self) is None, copy != 0)
                os.pwrite(self.bus, struct.pack("<I", word), display.PLANE + 0x800 + 4 * copy)
        self.assertEqual(planes.stable_layers(self)[1][:5], b"layer")

    def test_720p_overlay_uses_the_latched_size_and_exact_pitch(self):
        table = display.PLANE + 0x800
        size = 1280 * 720 * 4
        current = planes.SX7A_LOGO_AREA - size
        other = current - size
        self.scanout_pages = self.enterContext(planes.scanout_map(self.ram))
        os.pwrite(self.video, struct.pack("<I", current), planes.SX7A_LATCHED_OVERLAY)
        os.pwrite(self.video, struct.pack("<I", 5120), planes.SX7A_LATCHED_HD_STRIDE)
        os.pwrite(self.ram, b"\0\0\0\xff" * (size // 4), current)
        os.pwrite(self.ram, b"NEXT", other)

        def put(index, value):
            os.pwrite(self.bus, struct.pack("<I", value), table + 4 * index)

        for uhd, scale in ((False, 0x02ab02aa), (True, 0x01550155)):
            self.switches(0, 6)
            self.table(table, current, direct_4k=uhd)
            self.assertIsNone(planes.stable_layers(self))
            for index in (4, 18):
                put(index, 0x01400140)
            put(12, 1280 << 16 | 720)
            put(5, scale)
            frame = planes.stable_layers(self)
            self.assertEqual(len(frame[1]), size)
            self.assertEqual(planes.layer_status(*frame), "Black overlay")
            self.switches(0, 5)
            self.assertIsNone(planes.stable_layers(self))
            self.switches(0, 6)
            put(5, scale ^ 1)
            self.assertIsNone(planes.stable_layers(self))
            put(5, scale)
            put(8, 0x800117)
            for addr in (other + 64, current, current + 64, other):
                put(2, 0xc0000000 | addr >> 4)
                put(22, addr >> 4)
                self.assertEqual(planes.stable_layers(self, frame), frame if addr == other else None)
            os.pwrite(self.video, struct.pack("<I", other), planes.SX7A_LATCHED_OVERLAY)
            put(8, 0x800017)
            self.switches(0, 10)
            self.assertEqual(planes.stable_layers(self, frame)[1][:4], b"NEXT")
            os.pwrite(self.video, struct.pack("<I", current), planes.SX7A_LATCHED_OVERLAY)

    def test_720p_row_padding_never_reaches_the_picture(self):
        table = display.PLANE + 0x800
        stride, active = 7680, 5120
        size = stride * 720
        current = planes.SX7A_LOGO_AREA - size
        other = current - size
        pages = self.enterContext(planes.scanout_map(self.ram))
        rows = [struct.pack("<I", 0xff000000 | y) * 1280 for y in range(720)]
        data = b"".join(row + b"\xee" * (stride - active) for row in rows)
        os.pwrite(self.ram, data, current)
        os.pwrite(self.video, struct.pack("<I", current), planes.SX7A_LATCHED_OVERLAY)
        self.switches(0, 6)
        self.table(table, current)

        def put(index, value):
            os.pwrite(self.bus, struct.pack("<I", value), table + 4 * index)

        def read(pages=None, previous=None):
            return planes.stable_plane(self, 39, secondary=True, pages=pages, previous=previous)

        put(12, 1280 << 16 | 720)
        put(5, 0x02ab02aa)
        for index in (4, 18):
            put(index, 0x014001e0)
        for bad in (0, 5120, stride + 16, 0xffffffff):
            os.pwrite(self.video, struct.pack("<I", bad), planes.SX7A_LATCHED_HD_STRIDE)
            self.assertIsNone(read())
        os.pwrite(self.video, struct.pack("<I", stride), planes.SX7A_LATCHED_HD_STRIDE)
        frame = read(pages)
        self.assertEqual(frame, b"".join(rows))
        self.assertEqual(read(), frame)
        self.assertIs(read(pages, frame), frame)
        self.assertEqual(planes.selected(self.bus, 6, frcx_panel=39, secondary=True, video=self.video), current)
        put(8, 0x800117)
        for addr in (other + 64, current, current + 64, other):
            put(2, 0xc0000000 | addr >> 4)
            put(22, addr >> 4)
            self.assertEqual(read(pages, frame), frame if addr == other else None)
        for index in (4, 18):
            put(index, 0x01400140)
        self.assertIsNone(read(pages, frame))
        # A changed stride during the read also invalidates an otherwise
        # complete capture, even with the same address and slot number.
        for index in (4, 18):
            put(index, 0x014001e0)
        copy = planes._pixels

        def repitch(*args):
            pixels = copy(*args)
            os.pwrite(self.video, struct.pack("<I", 5120), planes.SX7A_LATCHED_HD_STRIDE)
            for index in (4, 18):
                put(index, 0x01400140)
            return pixels

        with patch.object(planes, "_pixels", repitch):
            self.assertIsNone(read(pages, frame))

    def test_next_page_queued_for_every_refresh(self):
        # The application can submit n+1 while n is still being scanned.
        # All three allocations on a plane use the same hardware slot.
        self.scanout_pages = self.enterContext(planes.scanout_map(self.ram))
        pages = [0x2b700000 + i * display.SIZE for i in range(3)]
        for i, page in enumerate(pages):
            os.pwrite(self.ram, bytes([i + 1]), page)
        for plane, table, latch in ((0, planes.SX7A_OSD, planes.SX7A_LATCHED_PRIMARY),
                                    (1, display.PLANE + 0x800, planes.SX7A_LATCHED_OVERLAY)):
            old = None
            for i in range(6):
                generation = (i + 1) * 4
                if plane:
                    self.switches(0, generation + 1)
                else:
                    self.switches(generation + 3, 0)
                os.pwrite(self.video, struct.pack("<I", pages[i % 3]), latch)
                self.table(table, pages[(i + 1) % 3])
                os.pwrite(self.bus, b"\x01", table + 0x21)
                layers, reason = planes.capture_layers(self, old)
                self.assertIsNone(reason)
                self.assertEqual(layers[plane][0], i % 3 + 1)
                self.assertIsNone(layers[1 - plane])
                old = layers

    def test_primary_picture_moves_by_whole_rows(self):
        # Lumo changes only the row that a switch starts with. The next
        # start is already requested while the last one is on the screen.
        self.scanout_pages = self.enterContext(planes.scanout_map(self.ram))
        first = planes.SX7A_BUFFERS[0]
        for row in range(0, 3240, 60):
            os.pwrite(self.ram, row.to_bytes(2, "little"), first + row * display.PITCH)
        old = None
        for generation, row in enumerate((60, 420, 1020, 1140, 2100), start=1):
            self.switches(4 * generation + 3, 0)
            os.pwrite(self.video, struct.pack("<I", first + row * display.PITCH), planes.SX7A_LATCHED_PRIMARY)
            for ahead, asked in ((0, b"\0"), (60, b"\x01")):
                self.table(planes.SX7A_OSD, first + (row + ahead) * display.PITCH)
                os.pwrite(self.bus, asked, planes.SX7A_OSD + 0x21)
                old, reason = planes.capture_layers(self, old)
                self.assertIsNone(reason)
                self.assertEqual(int.from_bytes(old[0][:2], "little"), row)
        for wrong in (first - display.PITCH, first + 16):
            os.pwrite(self.video, struct.pack("<I", wrong), planes.SX7A_LATCHED_PRIMARY)
            self.assertIsNone(planes.stable_layers(self))

    def test_queued_overlay_cannot_replace_or_tear_the_current_page(self):
        table = display.PLANE + 0x800
        a, b = 0x2b700000, 0x2b700000 + display.SIZE
        self.switches(0, 5)
        self.table(table, b)
        os.pwrite(self.bus, b"\x01", table + 0x21)
        for invalid in (0, a + 4, planes.SX7A_LOGO_AREA, b - 64, b):
            os.pwrite(self.video, struct.pack("<I", invalid), planes.SX7A_LATCHED_OVERLAY)
            self.assertIsNone(planes.stable_layers(self))
        os.pwrite(self.video, struct.pack("<I", a), planes.SX7A_LATCHED_OVERLAY)
        # Treat a torn descriptor or unrequested address change as unstable.
        for word in (0, 1, 2, 4, 8, 12, 18, 20, 21, 22):
            offset = table + 4 * word
            original = os.pread(self.bus, 4, offset)
            os.pwrite(self.bus, bytes(4), offset)
            self.assertIsNone(planes.stable_layers(self))
            os.pwrite(self.bus, original, offset)
        os.pwrite(self.bus, b"\0", table + 0x21)
        self.assertIsNone(planes.stable_layers(self))
        os.pwrite(self.bus, b"\x01", table + 0x21)
        original = planes._pixels

        def change_latch(*args):
            frame = original(*args)
            self.switches(0, 9)
            os.pwrite(self.video, struct.pack("<I", b), planes.SX7A_LATCHED_OVERLAY)
            os.pwrite(self.bus, b"\0", table + 0x21)
            return frame

        with patch.object(planes, "_pixels", side_effect=change_latch) as read:
            self.assertIsNone(planes.stable_layers(self))
            read.assert_called_once()
