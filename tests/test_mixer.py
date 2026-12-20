# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the HDMI 5 observer with anonymous memory and synthesized ARGB pages."""

import os
import struct

from sim import board_monitor, media, sx7a_cables as cables, sx7a_mixer as mixer
from sim import sx7b_display as planes, sx7_display as display
from tests import test_scanout


class MixerHistory(test_scanout.ScanoutMemory):
    def setUp(self):
        super().setUp()
        self.scanout_pages = self.enterContext(planes.scanout_map(self.ram))
        self.primary = planes.SX7A_BUFFERS[0]
        self.overlay = 0x2a000000
        self.table(planes.SX7A_OSD, self.primary)
        self.table(display.PLANE + 0x800, self.overlay)
        self.switches(5, 9)
        os.pwrite(self.video, struct.pack("<I", self.overlay), planes.SX7A_LATCHED_OVERLAY)
        os.pwrite(self.video, bytes([1]), planes.FRCX_COVER)
        self.picture = (5, 0x8010)
        os.pwrite(self.video, cables.ROUTING.pack(6, 0, 0x58010), cables.FRC)
        self.history = mixer.History()
        self.previous = None

    def poll(self):
        before = mixer.sample(self, self.picture)
        capture = self.history.visibility.capture(self, self.previous)
        layers = capture[0] if capture else None
        message = self.history.observe(self, before, layers, self.previous)
        if layers is not None:
            self.previous = layers
        return message

    def settled(self):
        self.assertIsNone(self.poll())
        message = self.poll()
        self.assertIsNotNone(message)
        self.assertIsNone(self.poll())
        return message

    def test_explicit_hide_and_restore_with_no_flip(self):
        visibility = mixer.Visibility()
        black = bytes((0, 0, 0, 255)) * (display.SIZE // 4)
        os.pwrite(self.ram, black, self.overlay)
        raw, hidden = visibility.capture(self, None)
        self.assertFalse(hidden)
        for enabled, local, expected in ((1, 1, False), (0, 1, False), (0, 0, True),
                                         (1, 0, False), (1, 1, False)):
            os.pwrite(self.bus, bytes([enabled << 1]), display.PLANE + 0x1803)
            os.pwrite(self.bus, bytes([local << 2]), display.PLANE + 0x840)
            pair, hidden = visibility.capture(self, raw)
            self.assertEqual(hidden, expected)
            self.assertEqual(pair[1], black)
            self.assertEqual(planes.switches(self.video), (5, 9))
        os.pwrite(self.bus, bytes(4), display.PLANE + 0x1800)
        os.pwrite(self.bus, bytes(4), display.PLANE + 0x840)
        self.assertFalse(mixer.Visibility().capture(self, raw)[1])
        self.table(display.PLANE + 0x800, planes.STARTUP_OFFSET, startup=True)
        self.switches(5, 11)
        self.assertFalse(visibility.capture(self, raw)[1])

    def test_black_in_place_and_menu_behind_it(self):
        self.assertIn("Overlay clear", self.settled())
        black = bytes((0, 0, 0, 255)) * (display.SIZE // 4)
        os.pwrite(self.ram, black, self.overlay)
        msg = self.settled()
        self.assertIn("Primary clear · Black overlay · overlay flips 2", msg)
        self.assertIn("same flip, address, descriptor and mixer words", msg)
        os.pwrite(self.ram, bytes([255]) * 4, self.primary)
        self.assertIn("Primary graphics · Black overlay", self.settled())
        self.assertEqual(planes.layer_status(*self.previous), "Black overlay")
        os.pwrite(self.ram, bytes(4), self.primary)
        self.assertIn("Primary clear · Black overlay", self.settled())
        self.switches(5, 8)
        os.pwrite(self.video, bytes(4), planes.SX7A_LATCHED_OVERLAY)
        self.assertIn("Overlay off", self.settled())

    def test_blend_selection_uses_source_and_explicit_opacity(self):
        os.pwrite(self.bus, bytes([6]), mixer.BLENDER + 3)  # IDs 1 and 2
        os.pwrite(self.bus, bytes([4]), mixer.OVERLAY + 0x40)
        os.pwrite(self.bus, bytes([4]), mixer.OVERLAY + 0x29)
        os.pwrite(self.bus, bytes([6]), mixer.OVERLAY + 0x2c)  # source 3
        os.pwrite(self.bus, bytes([2]), mixer.OVERLAY + 0x37)
        os.pwrite(self.bus, struct.pack("<I", 1 << 13), mixer.OUTSIDE_ALPHA)
        self.assertIn("gate on · source 3 · alpha inside · opacity 0", self.settled())
        os.pwrite(self.bus, bytes([113]), mixer.OVERLAY + 0x64)
        self.assertIn("opacity 113 · overlay controls", self.settled())
        os.pwrite(self.bus, struct.pack("<I", 1 << 15), mixer.OUTSIDE_ALPHA)
        self.assertIn("alpha both", self.settled())
        os.pwrite(self.bus, bytes([0]), mixer.OVERLAY + 0x37)
        self.assertIn("opacity off", self.settled())
        os.pwrite(self.bus, bytes([207]), mixer.OVERLAY + 0x64)
        self.assertIsNone(self.poll())
        self.assertIsNone(self.poll())
        controls = mixer.controls(self.bus)
        self.assertTrue(controls.primary.global_on)
        self.assertIsNone(controls.primary.outside)
        self.assertEqual(controls.overlay, mixer.Plane(True, True, 3, True, True, None))
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        data = dict(sockets=dict(cables={}, screen_off=False), plane_controls=controls,
                    panel=board_monitor.panel_activity(self.video, link))
        report = board_monitor.describe("panel", data, ())
        for expected in ("Primary · plane 2", "Overlay · plane 1", "Alpha blend   both",
                         "Global/local  1 / 1", "Opacity override off"):
            self.assertIn(expected, report)

    def test_overlay_writes_are_diagnostic_only(self):
        link = self.enterContext(media.trial_disk("sx7mcu", 1 << 20))
        data = dict(sockets=dict(cables={}, screen_off=False),
                    panel=board_monitor.panel_activity(self.video, link))
        self.assertFalse(mixer.gate_activity(self.video))
        self.assertNotIn("Overlay writes", board_monitor.describe("panel", data, ()))
        for index, version in enumerate((b"GAT1", b"GAT2", b"GAT1")):
            os.pwrite(self.video, struct.pack("<4s9I", version, 3, 1098, 99, 5, 4, 3, 2, 8, index),
                      mixer.GATE_REPORT + index * 64)
        gates = mixer.gate_activity(self.video)
        self.assertEqual(gates, dict(ARM=mixer.GateActivity(1098, 99, 5, 4, 3, 2, 8, 0),
                                     AV=mixer.GateActivity(1098, 99, 5, 4, 3, 2, 8, 2)))
        report = board_monitor.describe("panel", dict(data, gate_activity=gates), ())
        for line in ("ARM       1,098 / 99 · 5 / 4", "AV        8 / 2 · 3 / 2"):
            self.assertIn(line, report)
        self.assertEqual(mixer.gates(self)[:2], (False, False))

    def test_hdmi_1_and_5_keep_independent_revisit_baselines(self):
        self.assertIn("HDMI 5", self.settled())
        self.picture = (1, 0x8010)
        os.pwrite(self.video, cables.ROUTING.pack(5, 0, 0x18010), cables.FRC)
        os.pwrite(self.bus, bytes([1]), mixer.BLENDER + 0x34)
        self.assertIn("HDMI 1", self.settled())
        self.picture = (5, 0x8010)
        os.pwrite(self.video, cables.ROUTING.pack(6, 0, 0x58010), cables.FRC)
        self.assertTrue(self.settled().endswith("mixer +34"))

    def test_gate_history_cannot_cross_direct_scanout(self):
        os.pwrite(self.bus, bytes([2]), mixer.BLENDER + 3)
        os.pwrite(self.bus, bytes([4]), mixer.OVERLAY + 0x40)
        self.assertIn("gate on", self.settled())
        os.pwrite(self.bus, bytes([0]), mixer.BLENDER + 3)
        os.pwrite(self.bus, bytes([0]), mixer.OVERLAY + 0x40)
        self.assertIn("gate off", self.settled())
        self.table(display.PLANE, self.primary)
        os.pwrite(self.bus, bytes(4), planes.SX7A_OSD + 0x20)
        self.assertIn("gate unknown", self.settled())
        self.assertTrue(mixer.controls(self.bus).direct)
        self.table(planes.SX7A_OSD, self.primary)
        self.assertIn("gate unknown", self.settled())
        self.assertFalse(self.history.visibility.enabled_seen)

    def test_unavailable_is_distinct_from_transparent(self):
        self.assertIn("Primary clear", self.settled())
        last = self.previous
        for table, reason in ((planes.SX7A_OSD, "primary"), (mixer.OVERLAY, "overlay")):
            os.pwrite(self.bus, bytes([1]), table + 0x21)  # pending request
            self.assertIsNone(self.poll())
            self.assertIs(self.previous, last)
            self.assertEqual(self.history.visibility.waiting, reason)
            os.pwrite(self.bus, bytes(1), table + 0x21)
        self.assertIsNone(self.poll())
        self.assertIsNone(self.history.visibility.waiting)

    def test_revisit_reports_offsets_only_and_ignores_interrupts(self):
        self.settled()
        self.picture = (1, 0x8010)
        self.assertIsNone(self.poll())
        self.picture = (5, 0x8010)
        for offset in (0x0c, 0x20, 0x34):
            os.pwrite(self.bus, b"data", display.PLANE + 0x1800 + offset)
        msg = self.settled()
        self.assertTrue(msg.endswith("mixer +34"), msg)
        self.assertNotIn("data", msg)

    def test_mixer_only_change_and_interrupt_noise(self):
        self.settled()
        for offset in (0x0c, 0x20):
            os.pwrite(self.bus, bytes([4]), display.PLANE + 0x1800 + offset)
        self.assertIsNone(self.poll())
        self.assertIsNone(self.poll())
        os.pwrite(self.bus, bytes([1]), display.PLANE + 0x1804)
        self.assertTrue(self.settled().endswith("mixer +04"))

    def test_unstable_or_unrouted_frames_do_not_supply_a_baseline(self):
        before = mixer.sample(self, self.picture)
        layers = planes.stable_layers(self)
        os.pwrite(self.bus, bytes([1]), display.PLANE + 0x1800)
        self.assertIsNone(self.history.observe(self, before, layers, layers))
        self.assertIsNone(self.history.pending)
        os.pwrite(self.video, bytes(4), planes.SX7A_LATCHED_OVERLAY)
        self.assertIsNone(self.poll())
        self.assertIsNone(self.poll())
        self.assertFalse(self.history.last_by_port)
        os.pwrite(self.video, struct.pack("<I", self.overlay), planes.SX7A_LATCHED_OVERLAY)
        for offset in (planes.FRCX_SCREEN, planes.FRCX_COVER, cables.FRC, cables.FRC + 8):
            old = os.pread(self.video, 4, offset)
            os.pwrite(self.video, bytes([2, 0, 0, 0]), offset)
            self.assertIsNone(mixer.sample(self, self.picture))
            os.pwrite(self.video, old, offset)
        self.assertNotIn("mixer", self.settled())
