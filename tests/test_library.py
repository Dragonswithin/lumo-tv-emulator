# SPDX-License-Identifier: GPL-2.0-or-later
"""Check private, per-model firmware references without loading a TV."""

from dataclasses import replace
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from sim import library, profile


class LibraryTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))
        self.lib = library.Library(profile.DEFAULT, self.root)
        self.card = self.root / "first build.img"
        with self.card.open("wb") as stream:
            stream.truncate(profile.DEFAULT.card_bytes)
        self.update = self.root / "release.utv"
        self.update.write_bytes(b"local synthetic test data")

    def test_separate_models_and_reopen(self):
        self.assertEqual(self.lib.entries(), [])
        self.assertFalse(self.lib.path.exists())
        self.lib.remember("Setup", self.card, update=False)
        self.lib.remember("Release", self.update, update=True)
        other = library.Library(replace(profile.DEFAULT, code="TEST"), self.root)
        self.assertEqual(other.entries(), [])
        self.assertFalse(other.path.exists())
        self.assertEqual(self.lib.path.stat().st_mode & 0o777, 0o600)
        self.assertNotIn(self.update.read_bytes(), self.lib.path.read_bytes())
        persisted = library.Library(profile.DEFAULT, self.root)
        self.assertEqual([(e.name, e.update) for e in persisted.entries()], [("Release", True), ("Setup", False)])
        persisted.remember("HDMI-1", self.card, update=False)
        self.assertEqual(len(self.lib.entries()), 2)
        self.lib.forget(self.update)
        self.assertEqual(persisted.entries()[0].name, "HDMI-1")
        self.assertEqual(self.update.read_bytes(), b"local synthetic test data")
        self.assertEqual(self.card.stat().st_size, profile.DEFAULT.card_bytes)

    def test_invalid_or_missing_file(self):
        for path, update in ((self.update, False), (self.card, True), (self.root, False)):
            with self.subTest(path=path), self.assertRaises(ValueError):
                self.lib.remember("Wrong", path, update=update)
        self.lib.remember("Update", self.update, update=True)
        self.update.unlink()
        self.assertEqual(len(self.lib.entries()), 1)
        self.lib.forget(self.update)
        self.assertEqual(self.lib.entries(), [])

    def test_locate_preserves_name_and_kind(self):
        self.lib.remember("Wizard", self.card, update=False)
        previous, = self.lib.entries()
        target = self.card.rename(self.root / "moved.img")
        with self.assertRaisesRegex(ValueError, "same kind"):
            self.lib.locate(previous, self.update)
        self.assertEqual(self.lib.entries(), [previous])
        result = self.lib.locate(previous, target)
        self.assertEqual(result, replace(previous, path=str(target)))
        self.assertEqual(self.lib.entries(), [result])
        self.assertEqual(target.stat().st_size, profile.DEFAULT.card_bytes)
        self.assertFalse(self.card.exists())

    def test_locate_will_not_overwrite_another_reference_or_restore_a_deleted_one(self):
        self.lib.remember("First", self.update, update=True)
        previous, = self.lib.entries()
        other = self.root / "new.utv"
        other.write_bytes(b"sample")
        self.lib.remember("Second", other, update=True)
        before = self.lib.path.read_bytes()
        with self.assertRaisesRegex(ValueError, "already"):
            self.lib.locate(previous, other)
        self.assertEqual(self.lib.path.read_bytes(), before)
        self.lib.forget(self.update)
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lib.locate(previous, self.update)
        self.assertEqual([item.name for item in self.lib.entries()], ["Second"])

    def test_name_and_save_failure_preserve_old_list(self):
        self.lib.remember("First", self.update, update=True)
        before = self.lib.path.read_bytes()
        second = self.root / "second.utv"
        second.write_bytes(b"second")
        for label in ("first", "", "X\nY", "A" * 73):
            with self.subTest(label=label), self.assertRaises(ValueError):
                self.lib.remember(label, second, update=True)
        with patch("sim.library.os.replace", side_effect=OSError), self.assertRaises(OSError):
            self.lib.remember("New", second, update=True)
        self.assertEqual(self.lib.path.read_bytes(), before)
        self.assertEqual(list(self.lib.path.parent.iterdir()), [self.lib.path])

    def test_damaged_list_is_not_replaced(self):
        self.lib.path.parent.mkdir(parents=True)
        self.lib.path.write_bytes(b"{broken")
        with self.assertRaises(ValueError):
            self.lib.remember("Setup", self.card, update=False)
        self.assertEqual(self.lib.path.read_bytes(), b"{broken")
