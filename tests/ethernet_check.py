# SPDX-License-Identifier: GPL-2.0-or-later
"""One ARM guest, one memory-only peer. No GUI, router or host network."""
import contextlib
import os
from pathlib import Path
import struct
import tempfile
import time

from sim import demo, machine, network


REPORT = 0x12000
RING = struct.Struct("<II")
# Both queues start empty. Only slot zero is used in this exchange.
TO_HOST = network.STATS.size
TO_DEVICE = TO_HOST + RING.size + 128 * 1520
REQUEST = bytes.fromhex("02 00 00 00 00 02 02 00 00 00 00 01 88 b5") + b"\x5a" * 50
REPLY = REQUEST[6:12] + REQUEST[:6] + REQUEST[12:14] + b"\xa5" * 50


def exercise(board):
    def report(stage):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            board.poll()
            words = struct.unpack("<15I", os.pread(board.ram, 60, REPORT))
            if words[0] == stage:
                return words
            time.sleep(.005)
        raise RuntimeError(f"Waiting for Ethernet stage {stage}, last ARM report {words}")

    def queues(at):
        return RING.unpack(os.pread(board.lan, RING.size, at))

    def publish(offset, value):
        if os.pwrite(board.lan, struct.pack("<I", value), offset) != 4:
            raise OSError("Could not publish the virtual Ethernet test state")

    assert board.uplinks.mode == "offline" and not board.uplinks.routers
    assert report(1)[1:3] == (0x1035, 0x7809)  # MAC version, carrier down
    assert queues(TO_HOST) == queues(TO_DEVICE) == (0, 0)
    publish(0, 1)  # Carrier for this memory peer only
    sent = report(2)
    # TX is pending with the summary enabled, invisible at the CPU until
    # the source is unmasked. The ARM then accepts and clears IRQ 61.
    assert sent[3:9] == (0x782d, 0x10001, 1023, 61, 0x10001, 0x20000), sent
    assert machine.read32(board.ram, 0x20000) == 0x70200000
    assert queues(TO_HOST) == (1, 0)
    frame = os.pread(board.lan, 66, TO_HOST + RING.size)
    assert frame == struct.pack("<H", len(REQUEST)) + REQUEST, frame
    publish(TO_HOST + 4, 1)  # Consumer tail
    print("PASS  ARM Ethernet carrier, TX DMA, masked completion and IRQ 61", flush=True)

    # Publish the producer head only after the entire reply is in slot zero.
    packet = struct.pack("<H", len(REPLY)) + REPLY
    if os.pwrite(board.lan, packet, TO_DEVICE + RING.size) != len(packet):
        raise OSError("Could not write the synthetic Ethernet reply")
    publish(TO_DEVICE, 1)
    received = report(3)
    assert received[9:14] == (61, 0x10040, 0x20020, 0, 0xa5a5a5a5), received
    assert queues(TO_DEVICE) == queues(TO_HOST) == (1, 1)
    assert machine.read32(board.ram, 0x20020) == (68 << 16) | 0x320
    assert os.pread(board.ram, 68, 0x20100) == REPLY + bytes(4)
    publish(0, 0)
    assert report(4)[14] == 0x7809
    stats = network.STATS.unpack(os.pread(board.lan, network.STATS.size, 0))
    assert stats[:5] == (0, 1, 1, 0, 0) and stats[5] >= 3 and stats[6:8] == (2, 1), stats
    assert not any(stats[8:]) and not board.uplinks.routers
    print("PASS  ARM RX DMA, descriptor wrap, IRQ clear and loss of carrier", flush=True)


def main():
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as work:
        card = demo.create_card(Path(work), ethernet_test=True)
        with contextlib.ExitStack() as stack:
            board = machine.Machine(stack, card, network_mode="offline")
            exercise(board)
        assert all(task.poll() is not None for task in board.tasks.values())


if __name__ == "__main__":
    main()
