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

    def test_region_streams_in_card_order(self):
        chunks = {"boot0": b"First", "boot1": b"Other", "rpmb": b"12", "user": self.payload}
        model = replace(self.model, regions=tuple((key, len(data)) for key, data in chunks.items()))
        expected = b"".join(chunks.values())
        for prefix in ("", "mmcblk0", "mmcblk2"):
            with self.subTest(prefix=prefix):
                files = {}
                for key in reversed(chunks):
                    name = prefix if prefix and key == "user" else prefix + key
                    files[f"card/{name}.IMG"] = chunks[key]
                path = self.archive(files, compression=zipfile.ZIP_DEFLATED)
                original = path.read_bytes()
                with firmware.open_image(path, model) as (info, stream):
                    self.assertEqual(info.format, "ZIP regions")
                    self.assertEqual(info.size, len(expected))
                    self.assertEqual(stream.read(0), b"")
                    self.assertEqual(stream.read(11), expected[:11])
                    self.assertEqual(stream.read(), expected[11:])
                    self.assertEqual(stream.read(1), b"")
                with ExitStack() as session, patch.object(machine, "COPY_CHUNK", 7):
                    fd = machine.copy_card(session, path, model=model)
                    self.assertEqual(os.read(fd, info.size), expected)
                    os.pwrite(fd, b"edited", 3)
                self.assertEqual(original, path.read_bytes())
                self.assertFalse((self.work / "card").exists())

    def test_region_archive_requires_one_complete_card(self):
        model = replace(self.model, regions=(("boot0", 5), ("boot1", 5), ("rpmb", 2), ("user", 4)))
        card = dict(boot0=b"First", boot1=b"Other", rpmb=b"12", user=b"Lumo")
        for files in (dict(user=b"Lumo"), dict(card, boot0=b""), dict(card, boot1=b"too big"),
                      dict(card, **{"BOOT0.bin": b"First"}), dict(card, **{"other.img": bytes(16)}),
                      dict(card, **{"update.utv": b"x"}), dict(card, **{"updatelogic.txt": b""}),
                      dict(mmcblk1=b"Lumo", mmcblk1boot0=b"First", mmcblk1boot1=b"Other", mmcblk0rpmb=b"12"),
                      dict(boot0=b"First", boot1=b"Other", user=b"Lumo", **{"folder/rpmb": b"12"})):
            with self.subTest(files=tuple(files)), self.assertRaises(ValueError):
                firmware.inspect(self.archive(files), model)
        path = self.archive(card)
        path.write_bytes(path.read_bytes().replace(b"Other", b"Error"))
        with ExitStack() as session, self.assertRaisesRegex(ValueError, "archive"):
            machine.copy_card(session, path, model=model)
        path = self.work / "user.img"
        path.write_bytes(card["user"])
        with self.assertRaisesRegex(ValueError, "user area"):
            firmware.inspect(path, model)

    def test_card_folder_order_boundaries_and_disposable_writes(self):
        model = replace(self.model, regions=(("boot0", 5), ("boot1", 5), ("rpmb", 2), ("user", 4)))
        for index, names in enumerate((("boot0.img", "BOOT1.bin", "rpmb", "user.raw"),
                                       ("mmcblk3boot0", "mmcblk3boot1", "mmcblk3rpmb", "mmcblk3"))):
            folder = self.work / f"card {index}"
            folder.mkdir()
            files = dict(zip(names, (b"First", b"Other", b"12", b"Lumo")))
            for name in reversed(names):
                (folder / name).write_bytes(files[name])
            (folder / "notes").mkdir()
            (folder / "notes/boot0").write_bytes(b"other")
            os.mkfifo(folder / "unrelated")
            expected = b"FirstOther12Lumo"
            with firmware.open_image(folder, model) as (info, reader):
                self.assertEqual(info, firmware.Image("Region folder", len(expected)))
                self.assertEqual(reader.read(11), expected[:11])
                self.assertEqual(reader.read(), expected[11:])
            with ExitStack() as session, patch.object(machine, "COPY_CHUNK", 7):
                fd = machine.copy_card(session, folder, model=model)
                self.assertEqual(os.read(fd, len(expected)), expected)
                os.pwrite(fd, b"edited", 3)
            self.assertEqual({name: (folder / name).read_bytes() for name in names}, files)

    def test_card_folder_rejects_ambiguous_incomplete_and_indirect_regions(self):
        model = replace(self.model, regions=(("boot0", 5), ("boot1", 5), ("rpmb", 2), ("user", 4)))
        folder = self.work / "card"
        folder.mkdir()
        for name, size in model.regions:
            (folder / name).write_bytes(bytes(size))
        alias = self.work / "alias"
        alias.symlink_to(folder)
        with self.assertRaises(ValueError):
            firmware.inspect(alias, model)
        other = folder / "BOOT0.raw"
        other.write_bytes(bytes(5))
        with self.assertRaises(ValueError):
            firmware.inspect(folder, model)
        other.unlink()
        part = folder / "boot1"
        part.unlink()
        with self.assertRaisesRegex(ValueError, "boot1"):
            firmware.inspect(folder, model)
        for kind in ("symlink", "hardlink", "pipe", "directory", "wrong size", "mixed"):
            with self.subTest(kind=kind):
                if kind == "symlink":
                    part.symlink_to(folder / "boot0")
                elif kind == "hardlink":
                    part.hardlink_to(folder / "boot0")
                elif kind == "pipe":
                    os.mkfifo(part)
                elif kind == "directory":
                    part.mkdir()
                elif kind == "wrong size":
                    part.write_bytes(bytes(4))
                else:
                    part = folder / "mmcblk1boot1"
                    part.write_bytes(bytes(5))
                with self.assertRaises(ValueError):
                    firmware.inspect(folder, model)
                if kind == "directory":
                    part.rmdir()
                else:
                    part.unlink()

    def test_card_folder_rejects_changes_during_the_copy(self):
        model = replace(self.model, regions=(("primary", 4), ("secondary", 4)))
        for swap in (False, True):
            for name, _ in model.regions:
                (self.work / name).write_bytes(b"demo")
            with self.subTest(swap=swap), self.assertRaises(OSError):
                with firmware.open_image(self.work, model) as (_, reader):
                    self.assertEqual(reader.read(4), b"demo")
                    if swap:
                        (self.work / "primary").rename(self.work / "original")
                    (self.work / "primary").write_bytes(b"new!")
                    self.assertEqual(reader.read(4), b"demo")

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
