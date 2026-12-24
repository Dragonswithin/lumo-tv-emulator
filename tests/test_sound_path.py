# SPDX-License-Identifier: GPL-2.0-or-later
"""Check how sim/sound_path.py follows the audio processor's routes and words its settings.

Registers are made up and written in the layout of hardware/lumo-sound.h.
"""

import os
import re
import struct
import tempfile
import unittest
from pathlib import Path

from sim import sound_path

HEADER = (Path(__file__).resolve().parents[1] / "hardware/lumo-sound.h").read_text()
# Speakers: output 1, tone control, equalizers 2 and 1, trims, line 0. Optical: trims, line 1.
ROUTES = {0x20: 0x2e2f, 0x36: 0x6263, 0x8052: 0x98, 0x90: 0x9a9b, 0x96: 0x7273, 0x8062: 0x3a,
          0x0d: 0xaeaf, 0x4d: 0x696a, 0x8059: 0x3a, 0x34: 0x8488}


class SoundPath(unittest.TestCase):
    def state(self, delay=98, control=0xc0000000, **changes):
        registers = ROUTES | {int(name[1:], 16): value for name, value in changes.items()}
        with tempfile.TemporaryFile() as file:
            os.ftruncate(file.fileno(), 1 << 20)
            self.assertIsNone(sound_path.read(file.fileno()))
            words = [number << 16 | value for number, value in registers.items()]
            os.pwrite(file.fileno(), struct.pack(f"<2I2h{7 + len(words)}I", 48000, 5, 0, 0, delay, control, 100, 4876,
                                                 0, 0, len(words), *words), 0x40000)
            return sound_path.read(file.fileno())

    def test_lists_the_stages_in_order(self):
        lines = sound_path.lines(self.state(r50=0xfac0, r53=0xff00, r8066=1, r64=0x08f8, r62=1))
        first = lines.index("Speakers")
        self.assertEqual(lines[first:first + 14], [
            "Speakers", "  AV core output 1", "  Tone control", "  Parametric EQ 2   Not set up",
            "  Parametric EQ 1   Not set up", "  Speaker trim      0 / -1 dB", "  Delay line 0      2.1 ms", "",
            "Optical PCM", "  AV core output 1", "  Optical volume    0 / 0 dB", "  Delay line 1      Stopped", "",
            "Speaker volume -5.25 dB"])
        self.assertEqual(lines[-7:], ["Tone control", "Mode          Graphic, 5 bands", "100 Hz        +1 dB",
                                      "300 Hz        -1 dB", "1 kHz         +0 dB", "3 kHz         +0 dB",
                                      "10 kHz        +0 dB"])

    def test_words_the_settings(self):
        state = self.state(r97=12 << 11 | 300, r98=20 << 11 | 400, r8097=21, r8096=24, r63=0x1008)
        lines = sound_path.lines(state)
        self.assertIn("  Parametric EQ 2   Set", lines)
        self.assertIn("   300 Hz     -7 dB · quality 21", lines)
        self.assertIn(" 4,000 Hz     +1 dB · quality 0", lines)
        self.assertIn("Bass          +2 dB", lines)
        self.assertEqual(sound_path.lines(None), ["Waiting for the AV core"])

    def test_follows_a_program_through_the_mixer(self):
        # As in a stock guest. The mixer's first source is the sound of the menus.
        routes = {0x8062: 0x5c, 0x168: 0x7c7d, 0x8100: 0x4a, 0x8102: 0x86, 0x7c: 0xa6a7, 0x10c: 0x8081,
                  0x77: 0xacad, 0x10f: 0x3a3b, 0xe205: 0x8000, 0xe107: 1}
        lines = sound_path.lines(self.state(**{f"r{number:x}": value for number, value in routes.items()}))
        self.assertEqual(lines[1:9], [
            "  AV core output 1", "  Volume leveling   On, approximated", "  Surround decoder", "  Surround effects  Off",
            "  Surround", "  Mixer 2", "  Voice", "  Tone control"])

    def test_survives_odd_routes(self):
        self.assertEqual(sound_path.path({0x20: 0x2e2f, 0x36: 0x2e2f}, 0x20)[0], "Loop")
        self.assertEqual(sound_path.path({0x20: 0xe0e1}, 0x20), ("Source 0xe0", []))
        self.assertEqual(sound_path.path({}, 0x20), ("Nothing connected", []))

    def test_every_register_is_published(self):
        table = re.search(r"snd_stages\[\] = \{(.*?)\};", HEADER, re.S)[1]
        published = {int(n, 16) for n in re.findall(r"0x[0-9a-f]+", table)} | {sound_path.SPEAKERS, sound_path.MODE}
        used = {0xe107, 0xe205, 0x8066, 0x8064, 0x62, 0x63, 0x64, 0x65, 0x66, 0x50, sound_path.OPTICAL}
        for stage in sound_path.STAGES:
            used |= {stage.register + 2 * k for k in range(stage.pairs)} | ({stage.trim, stage.trim + 1} if stage.trim else set())
        for overall, bands, quality in sound_path.EQUALIZERS.values():
            used |= {overall, *bands, *quality}
        self.assertLessEqual(used, published)


if __name__ == "__main__":
    unittest.main()
