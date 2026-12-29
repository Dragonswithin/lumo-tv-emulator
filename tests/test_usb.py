# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify both file system structure and the USB copy independently of the guest."""

from contextlib import ExitStack
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zipfile

from sim import board_monitor, usb_media as media, usb, profile


class Volumes(unittest.TestCase):
    def setUp(self):
        self.stack = self.enterContext(ExitStack())
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.")))
        self.package = self.folder / "release.zip"
        self.name = "synthetic-release-8.2.utv"
        self.payload = b"firmware test" * 4097

    def make_zip(self, selector):
        with zipfile.ZipFile(self.package, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr(self.name, self.payload)
            archive.writestr("updatelogic.txt", selector)

    def contents(self, drive):
        # Independent FAT reader for the first partition. Follow each allocation
        # chain to the end rather than assuming file data is contiguous.
        fd = drive.fd
        self.assertEqual(os.fstat(fd).st_nlink, 0)
        with self.assertRaises(OSError):
            os.pwrite(fd, b"x", 0)
        mbr = os.pread(fd, 512, 0)
        self.assertEqual(mbr[-2:], b"\x55\xaa")
        lba, count = struct.unpack_from("<II", mbr, 454)
        self.assertEqual(512 * (lba + count), drive.size)
        vbr = os.pread(fd, 512, lba * 512)
        self.assertEqual(vbr[-2:], b"\x55\xaa")
        sector, unit, skip, copies = struct.unpack_from("<HBHB", vbr, 11)
        fat_size, = struct.unpack_from("<I", vbr, 36)
        root, = struct.unpack_from("<I", vbr, 44)
        self.assertEqual((sector, copies), (512, 2))
        offset = (lba + skip) * sector
        fat = os.pread(fd, fat_size * sector, offset)
        self.assertEqual(fat, os.pread(fd, len(fat), offset + len(fat)))
        offset += copies * len(fat)
        self.assertEqual(drive.root, offset + (root - 2) * unit * sector)
        taken = set()

        def chain(cluster):
            out = bytearray()
            while 2 <= cluster < 0x0ffffff8:
                self.assertNotIn(cluster, taken)
                taken.add(cluster)
                block = unit * sector
                out += os.pread(fd, block, offset + (cluster - 2) * block)
                cluster, = struct.unpack_from("<I", fat, cluster * 4)
            return out

        result = {}
        chunks = []
        directory = chain(root)
        for start in range(0, len(directory), 32):
            row = directory[start:start+32]
            if not row[0]:
                break
            if row[11] == 0x0f:
                chunks.insert(0, row[1:11] + row[14:26] + row[28:32])
            elif row[11] != 8:
                name = b"".join(chunks).decode("utf-16-le").split("\0", 1)[0]
                chunks.clear()
                cluster, length = struct.unpack_from("<HI", row, 26)
                data = chain(cluster + (int.from_bytes(row[20:22], "little") << 16))
                self.assertGreaterEqual(len(data), length)
                result[name] = bytes(data[:length])
        return result

    def test_release_zip(self):
        for text in (self.name.encode(), b"", self.name.encode() + b"\n"):
            with self.subTest(selector=text):
                self.make_zip(text)
                before = self.package.read_bytes()
                drive = media.update_drive(self.stack, self.package)
                self.assertEqual(self.contents(drive), {self.name: self.payload, "updatelogic.txt": text})
                self.assertEqual(self.package.read_bytes(), before)

    def test_standalone_and_sample(self):
        path = self.folder / self.name
        path.write_bytes(self.payload)
        drive = media.update_drive(self.stack, path)
        self.assertEqual(self.contents(drive), {self.name: self.payload, "updatelogic.txt": self.name.encode()})
        files = self.contents(media.sample_drive(self.stack))
        self.assertEqual(set(files), {"Color bars.bmp", "Read me.txt"})
        self.assertEqual(files["Color bars.bmp"][:2], b"BM")

    @unittest.skipUnless(shutil.which("mtype"), "Optional external FAT reader")
    def test_mtools_readback(self):
        self.make_zip(self.name.encode())
        drive = media.update_drive(self.stack, self.package)
        data = subprocess.check_output(["mtype", "-i", f"/proc/self/fd/{drive.fd}@@1048576",
                                        "::/" + self.name], pass_fds=(drive.fd,))
        self.assertEqual(data, self.payload)

    def test_cancel(self):
        self.make_zip(self.name.encode())

        def cancel(done, total):
            if done:
                raise InterruptedError("stop")

        with self.assertRaises(InterruptedError):
            media.update_drive(self.stack, self.package, progress=cancel)

    def test_read_samples_follow_the_attached_node(self):
        self.make_zip(self.name.encode())
        ports = usb.Ports(self.stack, profile.DEFAULT, self.package)
        self.assertEqual(ports._device(0, usb.UPDATE)["bus"], "usb-bus.0")
        self.assertEqual(ports._device(1, usb.UPDATE)["bus"], "usb-bus.2")
        rows = [{"node-name": "update", "stats": {"rd_operations": 9, "rd_bytes": 4608,
                                                  "failed_rd_operations": 1}}]
        self.assertEqual(ports.observe(rows), (9, 0))
        self.assertEqual(ports.observe(None), (9, 0))
        data = dict(card_io=None, usb_reads=ports.observe(None), usb_stats=tuple(ports.stats))
        self.assertIn("  4,608 bytes · read errors 1", board_monitor.describe("storage", data, ports.selected))
        ports.set_port(0, usb.EMPTY)
        ports.set_port(1, usb.UPDATE)
        self.assertEqual(ports.stats, [None, None])
        self.assertEqual(ports.observe(rows), (0, 9))
        self.assertEqual(ports.observe([]), (0, 0))
        self.assertEqual(ports.stats, [None, None])

    def test_report_slots_do_not_limit_drive_contents(self):
        one, two, three = (8192, 6000), (16384, 91), (20480, 20)
        with tempfile.TemporaryFile() as video:
            fd = video.fileno()
            for entries, slots in [
                ((one, two, three), (*one, *two)),
                ((one,), (*one, 0, 0)),
                ((), (0, 0, 0, 0)),
            ]:
                drive = media.Drive(-1, "Sample", 32768, 4096, entries)
                usb._publish(fd, 0, drive)
                data = os.pread(fd, usb.SLOT, usb._slot(0))
                self.assertEqual(usb.LAYOUT.unpack_from(data), (4096, *slots))
                self.assertFalse(any(data[usb.LAYOUT.size:]))

    def test_completed_usb_reads_are_per_insertion(self):
        self.make_zip(self.name.encode())
        ports = usb.Ports(self.stack, profile.DEFAULT, self.package)
        drive = ports.drives[usb.UPDATE]
        for (start, length), expected in zip(drive.files, (self.payload, self.name.encode()), strict=True):
            self.assertEqual(os.pread(drive.fd, length, start), expected)
        with tempfile.TemporaryFile() as video:
            fd = video.fileno()
            ports.prepare(fd)
            self.assertIsNone(ports.transfers())  # engine has not advertised the feature
            os.pwrite(fd, usb.VERSION, usb.REPORT + 4)
            self.assertEqual(ports.transfers(), (usb.Transfers(*([0] * 8)), None))
            offset = usb._slot(0) + usb.LAYOUT.size
            counts = usb.Transfers(3, 5120, 512, 4096, 0, 8, 0, 8)
            os.pwrite(fd, usb.READS.pack(5, 0, *counts[:8], 0, 0), offset)
            self.assertEqual(ports.transfers(), (None, None))
            os.pwrite(fd, usb.READS.pack(6, 0, *counts[:8], 0, 0), offset)
            self.assertEqual(ports.transfers(), (counts, None))
            data = dict(card_io=None, usb_reads=(4, 0), usb_transfers=ports.transfers())
            lines = board_monitor.describe("storage", data, ports.selected)
            self.assertIn("  Payload 0 B · prefix 0 B", lines)
            self.assertIn("  Selector 8 B · prefix 8 B", lines)
            self.assertFalse(any("Distinct" in line for line in lines))
            os.pwrite(fd, usb.READS.pack(8, usb.EXACT, 4, 5632, 512, 4096, 0, 16, 0, 8, 0, 8), offset)
            data["usb_transfers"] = ports.transfers()
            self.assertEqual(data["usb_transfers"][0].unique, (0, 8))
            lines = board_monitor.describe("storage", data, ports.selected)
            self.assertIn("  Selector 16 B · prefix 8 B", lines)
            self.assertIn("  Distinct selector bytes 8", lines)
            ports.set_port(0, usb.EMPTY)
            self.assertEqual(ports.transfers(), (None, None))
            ports.set_port(1, usb.UPDATE)
            ports.prepare(fd)
            self.assertIsNone(ports.transfers())
            os.pwrite(fd, usb.VERSION, usb.REPORT + 4)
            self.assertEqual(ports.transfers(), (None, usb.Transfers(*([0] * 8))))

    def test_socket_selection(self):
        self.make_zip(self.name.encode())
        ports = usb.Ports(self.stack, profile.DEFAULT, self.package)
        self.assertEqual(ports.selected, [usb.UPDATE, usb.EMPTY])
        for args in ((0, "drive"), (1, usb.UPDATE), (-1, usb.SAMPLE), (True, usb.EMPTY)):
            with self.assertRaises(ValueError):
                ports.set_port(*args)
        ports.set_port(0, usb.EMPTY)
        ports.set_port(1, usb.UPDATE)
        ports.set_port(0, usb.SAMPLE)
        self.assertEqual(ports.selected, [usb.SAMPLE, usb.UPDATE])
