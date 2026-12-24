# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise CPU build replacement in temporary checkouts, without compiling QEMU."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from sim import engine_build as builder, engines


def fixture(target, version, names=engines.ENGINE_NAMES):
    files = target / "programs"
    files.mkdir(parents=True)
    blobs = {name: name.encode() + version for name in names}
    for name, payload in blobs.items():
        (files / name).write_bytes(payload)
    (files / "SHA256SUMS").write_bytes(engines.checksums(blobs, names))


class EngineUpdate(unittest.TestCase):
    def setUp(self):
        work = self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv."))
        self.root = Path(work) / "public checkout"
        self.target = self.root / "build/engines"
        self.header = self.root / "hardware/lumo-light.h"
        for relative in ("hardware/lumo-light.h", "hardware/sx7-test.patch",
                         "tools/build-engines.sh", "tools/engines.sha256",
                         "native/controller.cpp", "native/router.c", "native/router-policy.h"):
            path = self.root / relative
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_bytes(b"test input")
        self.enterContext(redirect_stdout(io.StringIO()))
        self.compile = self.enterContext(patch.object(builder, "compile_engines"))
        self.compile.side_effect = lambda root, sources, stage, board: fixture(stage, self.header.read_bytes())

    def tearDown(self):
        if self.target.parent.is_dir():
            self.assertEqual(list(self.target.parent.glob(".lumo-*")), [])

    def test_first_build_and_reuse(self):
        self.assertTrue(builder.build(self.root))
        first = builder.inspect(self.target)
        self.assertFalse(builder.build(self.root))
        self.compile.assert_called_once()
        (self.root / "README.md").touch()
        self.assertFalse(builder.build(self.root))
        self.header.write_bytes(b"new hardware")
        self.assertTrue(builder.build(self.root))
        second = builder.inspect(self.target)
        self.assertNotEqual(first[0], second[0])
        self.assertNotEqual(first[1], second[1])
        self.assertTrue(builder.build(self.root, force=True))
        self.assertEqual(self.compile.call_count, 3)

    def test_legacy_build_refreshes_once_and_only_after_replacement_is_ready(self):
        fixture(self.target, b"old")
        self.assertIsNone(builder.inspect(self.target)[0])
        original = engines.load(self.target / "programs")

        def compile_new(root, sources, stage, board):
            fixture(stage, b"new")
            self.assertEqual(engines.load(self.target / "programs"), original)

        self.compile.side_effect = compile_new
        self.assertTrue(builder.build(self.root))
        self.assertFalse(builder.build(self.root))
        self.assertNotEqual(engines.load(self.target / "programs"), original)

    def test_build_of_an_older_emulator_is_replaced(self):
        for board, names in zip(builder.BOARDS, engines.LEGACY_NAMES, strict=True):
            target = builder.target_folder(self.root, board)
            fixture(target, b"older", names)
            self.assertIsNotNone(builder.inspect(target))
            with self.assertRaisesRegex(ValueError, "belongs to an older emulator"):
                engines.load(target / "programs")
            self.assertTrue(builder.build(self.root, board=board))
            self.assertEqual(set(engines.load(target / "programs")), set(engines.ENGINE_NAMES))
            self.assertFalse(builder.build(self.root, board=board))

    def test_boards_build_into_separate_folders(self):
        self.assertTrue(builder.build(self.root))
        self.assertTrue(builder.build(self.root, board="sx7b"))
        comparison = self.root / "build/engines-sx7b"
        self.assertEqual(self.compile.call_args.args[3], "sx7b")
        self.assertNotEqual(builder.inspect(self.target)[0], builder.inspect(comparison)[0])
        self.assertFalse(builder.build(self.root))
        self.assertFalse(builder.build(self.root, board="sx7b"))
        with self.assertRaisesRegex(ValueError, "Unknown board"):
            builder.build(self.root, board="sx7c")

    def test_change_of_a_native_source_triggers_rebuild(self):
        builder.build(self.root)
        for name in ("controller.cpp", "router.c", "router-policy.h"):
            (self.root / "native" / name).write_bytes(b"changed")
            self.assertTrue(builder.build(self.root))

    def test_failure_keeps_previous_build(self):
        fixture(self.target, b"unchanged")
        previous = builder.inspect(self.target)

        def fail(root, sources, stage, board):
            stage.mkdir()
            (stage / "unfinished").touch()
            raise subprocess.CalledProcessError(1, "compiler")

        self.compile.side_effect = fail
        with self.assertRaises(subprocess.CalledProcessError):
            builder.build(self.root)
        self.assertEqual(builder.inspect(self.target), previous)

    def test_no_replacement_after_a_source_or_target_change(self):
        fixture(self.target, b"unchanged")
        previous = builder.inspect(self.target)
        marker = self.target / "keep.txt"
        for path in (self.header, marker):
            def changed(root, sources, stage, board):
                fixture(stage, b"new")
                path.write_bytes(b"edited during build")

            self.compile.side_effect = changed
            with self.assertRaises(ValueError):
                builder.build(self.root)
            self.assertEqual(path.read_bytes(), b"edited during build")
            if path == marker:
                marker.unlink()
            self.assertEqual(builder.inspect(self.target), previous)

    def test_unknown_or_modified_files_prevent_rebuild(self):
        fixture(self.target, b"original")
        marker = self.target / "programs/unrelated"
        marker.write_bytes(b"preserve")
        with self.assertRaises(ValueError):
            builder.build(self.root, force=True)
        self.assertEqual(marker.read_bytes(), b"preserve")
        marker.unlink()
        program = self.target / "programs/lumo-controller"
        program.write_bytes(b"modified")
        with self.assertRaises(ValueError):
            builder.build(self.root)
        self.assertEqual(program.read_bytes(), b"modified")
        program.unlink()
        program.symlink_to(self.header)
        with self.assertRaises(ValueError):
            builder.build(self.root)
        self.assertTrue(program.is_symlink())
        self.compile.assert_not_called()

    def test_second_builder_leaves_first_alone(self):
        self.target.parent.mkdir()
        with builder.lock(self.target.parent), self.assertRaisesRegex(ValueError, "already running"):
            builder.build(self.root)
        self.compile.assert_not_called()

    def test_unavailable_atomic_exchange_keeps_the_working_set(self):
        fixture(self.target, b"previous")
        previous = builder.inspect(self.target)
        with patch.object(builder.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "mv")):
            with self.assertRaises(subprocess.CalledProcessError):
                builder.build(self.root)
        self.assertEqual(builder.inspect(self.target), previous)

    def test_changed_binary_and_manifest_do_not_match_build_record(self):
        builder.build(self.root)
        programs = self.target / "programs"
        blobs = engines.load(programs)
        blobs["lumo-controller"] = b"custom"
        (programs / "lumo-controller").write_bytes(blobs["lumo-controller"])
        (programs / "SHA256SUMS").write_bytes(engines.checksums(blobs))
        with self.assertRaisesRegex(ValueError, "record"):
            builder.build(self.root, force=True)
        self.assertEqual(engines.load(programs), blobs)
