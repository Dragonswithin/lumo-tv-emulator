# SPDX-License-Identifier: GPL-2.0-or-later
"""Only synthetic containers, with a compact stand-in for the card layout."""

from contextlib import ExitStack
from dataclasses import replace
import gzip
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

from sim import backends, firmware, machine, profile


class Images(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))
        self.payload = b"Lumo" + bytes(1024)
        self.model = replace(profile.M60_D1, regions=(("user", len(self.payload)),))

    def archive(self, files, **kwargs):
        path = self.work / "test.zip"
        with zipfile.ZipFile(path, "w", **kwargs) as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        return path

    def test_registry(self):
        self.assertIs(profile.resolve("m60-d1"), profile.M60_D1)
        self.assertEqual(profile.M60_D1.card_bytes, 3_964_141_568)
        self.assertEqual(tuple(k for k, _ in profile.M60_D1.regions), ("boot0", "boot1", "rpmb", "user"))
        with self.assertRaises(ValueError):
            profile.resolve("unknown")
        with self.assertRaises(ValueError):
            profile.require_sx7a(self.model)

    def test_model_registration_and_dispatch(self):
        self.assertIs(backends.for_model(profile.M60_D1).guest, machine.Machine)
        with self.assertRaises(ValueError):
            backends.for_model(self.model)
        with self.assertRaisesRegex(ValueError, "unique model code"):
            profile.registry(profile.DEFAULT, replace(profile.DEFAULT, brand="Another manufacturer"))
        other = replace(profile.DEFAULT, code="SECOND", backend="unavailable")
        with patch.object(profile, "MODELS", profile.registry(profile.DEFAULT, other)):
            with self.assertRaisesRegex(ValueError, "No emulator backend"):
                backends.for_model(profile.resolve("second"))
        for fields in (dict(code="../OTHER"), dict(regions=(("user", -1),)),
                       dict(usb_buses=()), dict(usb_buses=(0, 0))):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                replace(profile.DEFAULT, **fields)

    def test_cross_model_layout(self):
        path = self.work / "alternate"
        path.write_bytes(gzip.compress(self.payload))
        self.assertEqual(firmware.inspect(path, self.model).format, "gzip")
        with self.assertRaisesRegex(ValueError, "M60-D1"):
            firmware.inspect(path, profile.M60_D1)

    def test_zipped_card_and_large_directory_offsets(self):
        for encoding in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            with self.subTest(encoding=encoding), patch.object(zipfile, "ZIP64_LIMIT", 100):
                path = self.archive({"sub/anything.bin": self.payload}, compression=encoding)
            before = path.read_bytes()
            self.assertEqual(firmware.inspect(path, self.model).format, "ZIP")
            with ExitStack() as session:
                fd = machine.copy_card(session, path, model=self.model)
                self.assertEqual(os.read(fd, 2048), self.payload)
                os.pwrite(fd, b"changed", 0)
            self.assertEqual(path.read_bytes(), before)
            self.assertFalse((self.work / "sub").exists())

    def test_corrupt_zip_crc(self):
        path = self.archive({"tv.img": self.payload})
        path.write_bytes(path.read_bytes().replace(b"Lumo", b"Test"))
        with ExitStack() as session, self.assertRaisesRegex(ValueError, "archive"):
            machine.copy_card(session, path, model=self.model)

    def test_update_selection(self):
        for text in (b"", b"example.utv", b"example.utv\r\n"):
            with self.subTest(text=text):
                path = self.archive({"release/example.utv": self.payload, "release/updatelogic.txt": text})
                with firmware.open_image(path, self.model) as (info, stream):
                    self.assertTrue(info.update)
                    self.assertEqual((info.name, info.selector), ("example.utv", text))
                    self.assertEqual(stream.read(), self.payload)
                with ExitStack() as session, self.assertRaisesRegex(ValueError, "base card"):
                    machine.copy_card(session, path, model=self.model)
        path = self.work / "stock-2.3.UTV"
        path.write_bytes(self.payload)
        self.assertEqual(firmware.inspect(path).selector, b"stock-2.3.UTV")
        with self.assertRaisesRegex(ValueError, "UTV"):
            firmware.inspect(path, replace(self.model, update_format=None))

    def test_incomplete_or_ambiguous_inputs(self):
        for files in ({"../bad.utv": b"x"}, {"/bad.utv": b"x"}, {"bad.txt": b"a"},
                      {"a.utv": b"x", "updatelogic.txt": b"wrong.utv"},
                      {"a.utv": b"x", "sub/updatelogic.txt": b"a.utv"},
                      {"a.utv": b"x", "b.utv": b"x"}, {"a.utv": b""},
                      {"a.img": self.payload, "b.raw": self.payload},
                      {"a.utv": b"x", "b.img": self.payload}):
            with self.subTest(files=list(files)), self.assertRaises(ValueError):
                firmware.inspect(self.archive(files), self.model)
        path = self.archive({"a.utv": b"ok"})
        path.write_bytes(path.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            firmware.inspect(path, self.model)
        link = self.work / "ref"
        link.symlink_to(path)
        with self.assertRaisesRegex(ValueError, "regular"):
            firmware.inspect(link, self.model)
