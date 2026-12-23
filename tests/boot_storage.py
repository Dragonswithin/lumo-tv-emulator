# SPDX-License-Identifier: GPL-2.0-or-later
"""eMMC checks for the generated boot card, run by tests/boot_check.py.

They compare what the ARM guest from demo/ reports in RAM at 0x10100 with
the card's contents and QEMU's block counters: the single and multi-block
transfers, the boot counter in the user area and the loader's refusal of
damaged data. Each check starts its own headless board on a generated card
and closes it again. The source card is only changed where a check damages
one byte and puts it back.
"""
import contextlib
import os
import struct
import time

from sim import demo, machine, qmp


def counter(boots):
    return demo.COUNTER.pack(b"LUMOBOOT", boots, boots ^ 0xffffffff)


def transfers_complete(board, extra_reads=0):
    io = board.card_io
    return io and io.reads >= demo.PAYLOAD // 512 + 2 + extra_reads and io.writes


def wait_for_transfers(guest, extra_reads=0):
    """The last SDMA read can finish between two monitor samples."""
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        guest.poll()
        if guest.display and transfers_complete(guest, extra_reads):
            return guest.card_io
        time.sleep(.01)
    raise AssertionError(("Incomplete demo transfer", guest.card_io))


def check_storage(board, boots):
    stage, ocr, resumes, count, error, command = struct.unpack("<6I", os.pread(board.ram, 24, 0x10100))
    assert stage == 6 and not error and command >> 24 == 17
    assert ocr >> 30 == 3 and resumes == demo.PAYLOAD // 4096 - 1
    assert os.pread(board.ram, demo.PAYLOAD, demo.ADDRESS) == os.pread(board.card, demo.PAYLOAD, demo.HANDOFF)
    assert count == boots and os.pread(board.card, demo.COUNTER.size, demo.COUNTER_OFFSET) == counter(boots)
    io = board.card_io
    assert io and (io.reads, io.writes) == (demo.PAYLOAD // 512 + 2, 1), (
        "Rebuild the engines for eMMC accounting", io)
    assert io.read_bytes == demo.PAYLOAD + 1024 and io.written_bytes == 512
    assert not (io.read_errors or io.write_errors)
    assert io.read_ns and io.write_ns, io
    print(f"PASS  eMMC boot0 SDMA, {resumes} boundary resumes, user block verified · boot {boots}", flush=True)


def check_card_copy(path, programs, boots):
    """Verify the transfer, the in-session write and the unchanged source."""
    with contextlib.ExitStack() as stack:
        guest = machine.Machine(stack, path, programs=programs)
        io = wait_for_transfers(guest)
        check_storage(guest, boots)
    with path.open("rb") as saved:
        saved.seek(demo.COUNTER_OFFSET)
        assert saved.read(demo.COUNTER.size) == counter(boots - 1)
    return io


def check_long_read(work, programs):
    """Stress the sector read path without imposing a host performance threshold."""
    from unittest.mock import patch
    folder = work / "long-read"
    folder.mkdir()
    with patch.object(demo, "PAYLOAD", 1920 * 1024):
        io = check_card_copy(demo.create_card(folder), programs, 1)
    print(f"PASS  {io.reads:,} eMMC reads in {io.read_ns / 1e6:.3f} ms of host I/O time", flush=True)


def check_multi_block(work, programs):
    """Round-trip complete and split eMMC sectors on a generated card."""
    folder = work / "multi-block"
    folder.mkdir()
    path = demo.create_card(folder, storage_test=True)
    start = demo.COUNTER_OFFSET - 512 * demo.COUNTER_SECTOR + 31 * 512
    pattern = bytes((i * 31 + (i >> 8)) & 255 for i in range(17 * 512))
    before = bytearray(b"\xa5" * (83 * 512))
    before[512:512 + len(pattern)] = pattern
    with path.open("r+b") as saved:
        saved.seek(start)
        saved.write(before)
    with contextlib.ExitStack() as stack:
        guest = machine.Machine(stack, path, programs=programs)
        io = wait_for_transfers(guest, extra_reads=3 * 17)
        stage, _, resumes, count, error, command = struct.unpack("<6I", os.pread(guest.ram, 24, 0x10100))
        assert stage == 6 and count == 1 and not error and command >> 24 == 18
        assert resumes == demo.PAYLOAD // 4096 - 1 + 10
        for addr in (0x40000, 0x50000, 0x60000):
            assert os.pread(guest.ram, len(pattern), addr) == pattern
        after = before.copy()
        for sector in (64, 96):
            index = (sector - 31) * 512
            after[index:index + len(pattern)] = pattern
        assert os.pread(guest.card, len(after), start) == after
        assert (io.reads, io.writes) == (demo.PAYLOAD // 512 + 2 + 3 * 17, 1 + 2 * 17), io
        assert (io.read_bytes, io.written_bytes) == (io.reads * 512, io.writes * 512)
        assert not (io.read_errors or io.write_errors)
    with path.open("rb") as saved:
        saved.seek(start)
        assert saved.read(len(before)) == before
    print("PASS  Multi-block eMMC round trip with 512- and 256-byte FIFO chunks", flush=True)


def check_loader_rejection(path, programs):
    """Damage the generated second stage or record. Neither may allow a write."""
    for offset, step in ((demo.HANDOFF + demo.PAYLOAD - 1, 3),
                         (demo.COUNTER_OFFSET, 4), (demo.COUNTER_OFFSET + 15, 4)):
        with path.open("r+b", buffering=0) as source:
            old = os.pread(source.fileno(), 1, offset)
            os.pwrite(source.fileno(), bytes([old[0] ^ 1]), offset)
            try:
                with contextlib.ExitStack() as stack:
                    guest = machine.Machine(stack, path, programs=programs)
                    deadline = time.monotonic() + 5
                    while time.monotonic() < deadline and not machine.read32(guest.ram, 0x10100) >> 31:
                        guest.poll()
                        time.sleep(.01)
                    assert machine.read32(guest.ram, 0x10100) == 0x80000000 | step
                    io = qmp.CardIO.sample(guest.clocks["arm"].request("query-blockstats"))
                    assert io.reads == demo.PAYLOAD // 512 + (step == 4) and not io.writes, io
                    assert not (io.write_errors or io.read_errors) and set(guest.tasks) == {"arm"}
                    for start in (0, demo.COUNTER_OFFSET):
                        size = demo.HANDOFF + demo.PAYLOAD if start == 0 else 512
                        assert os.pread(guest.card, size, start) == os.pread(source.fileno(), size, start)
            finally:
                os.pwrite(source.fileno(), old, offset)
    print("PASS  Rejected damaged payload, record label and count before writes", flush=True)
