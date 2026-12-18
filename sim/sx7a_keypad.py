# SPDX-License-Identifier: GPL-2.0-or-later
"""Contact closures on the two M60-D1 ladders. No firmware shortcuts."""

import time

from . import sx7_controller as controller


POWER = controller.KEY_POWER
INPUT = controller.KEY_INPUT
UP = controller.KEY_VOLUME_UP
DOWN = controller.KEY_VOLUME_DOWN
BUTTONS = {POWER: "Power", INPUT: "Input", UP: "Volume +", DOWN: "Volume −"}
CONTACTS = {b"K" + bytes([mask]): mask for mask in range(controller.KEY_MASK + 1)}
CANCEL = b"release"
HEARTBEAT_MS = 250
# A click shorter than the controller's scan/debounce time would disappear.
# A lost window must never leave a reset combination asserted indefinitely.
TAP_TICKS = controller.CLOCK_HZ * 180 // 1000
LOST_SECONDS = 1.5


def packet(mask):
    if type(mask) is not int or not 0 <= mask <= controller.KEY_MASK:
        raise ValueError("Expected M60-D1 button contacts")
    return b"K" + bytes([mask])


class Keypad:
    """One aligned word holds all contacts, including simultaneous presses.

    Timing the press on the C52 clock keeps it consistent across emulation
    speeds and standby. Only the UI liveness check uses host time.
    """

    def __init__(self, link):
        self.link = link
        self.mask = self.started = self.release = 0
        self.expires = None

    def clear(self):
        if self.mask:
            controller.keypad(self.link, 0)
        self.mask = self.started = self.release = 0
        self.expires = None

    def command(self, message):
        if message == CANCEL:
            self.clear()
            return
        if message == b"power":
            # Preserve the original one-shot power action.
            if not self.mask:
                self.started = controller.clock_ticks(self.link)
                self.release = self.started + controller.CLOCK_HZ
                self.mask = POWER
                controller.keypad(self.link, POWER)
            return
        mask = CONTACTS[message]
        if not mask:
            if self.mask:
                self.release = self.started + TAP_TICKS
                self.poll()
            return
        self.expires = time.monotonic() + LOST_SECONDS
        self.release = 0
        if mask != self.mask:
            self.started = controller.clock_ticks(self.link)
            controller.keypad(self.link, mask)
            self.mask = mask

    def poll(self):
        if ((self.expires is not None and time.monotonic() >= self.expires) or
                (self.release and controller.clock_ticks(self.link) >= self.release)):
            self.clear()

    def status(self):
        ticks = controller.clock_ticks(self.link)
        held = max(0, ticks - self.started) if self.mask else 0
        return {"contacts": self.mask, "press": bool(self.mask), "controller_ticks": ticks,
                "held_ms": held * 1000 // controller.CLOCK_HZ}
