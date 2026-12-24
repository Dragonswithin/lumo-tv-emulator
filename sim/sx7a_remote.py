# SPDX-License-Identifier: GPL-2.0-or-later
"""One infrared remote and one private transport per live emulator window."""

from collections import deque
import os
import re
import struct

from . import profile, sx7_controller


def _commands():
    """One allowlist for the desktop and C52. Never accept raw user-supplied bytes."""
    commands = {}
    text = {}
    for line in (profile.PROJECT / "hardware/lumo-ir-keys.h").read_text(encoding="ascii").splitlines():
        if line.startswith("SX7_KEY("):
            entry = re.fullmatch(r"SX7_KEY\(([a-z][a-z0-9]*), +0x([0-9a-f]{2}), 0x([0-9a-f]{3})\)", line)
            if not entry or entry[1] in commands or bytes.fromhex(entry[2]) in commands.values():
                raise ValueError("Invalid M60-D1 remote command table")
            commands[entry[1]] = bytes.fromhex(entry[2])
            event = int(entry[3], 16)
            if 0x120 <= event <= 0x17e:
                text[chr(event - 0x100)] = entry[1]
            elif 1 <= event <= 10:
                text[str(event % 10)] = entry[1]
    if set(text) != set(map(chr, range(32, 127))):
        raise ValueError("Incomplete M60-D1 text keys")
    return commands, text


KEYS, CHARACTERS = _commands()
HOLD = b"H"  # follows the code of a key that is held for about 5 TV seconds
HOLD_MUTE = KEYS["mute"] + HOLD
COMMANDS = {**KEYS, "screenoff": HOLD_MUTE}
READY, WAIT, TRANSMITTED, FAILED = b"R", b"W", b"T", b"F"
STANDBY = b"S"
# These presses led to both a decoded key and a main-board power
# transition on a fresh standby C52. Live TV, Pluto and NAV_HOME did not.
WAKE_BUTTONS = ("power", "link", "home", "prime", "netflix", "watchfree", "disney", "hulu",
                "vudu", "iheart", "crackle", "xumo", "haystack", "redbox")
WAKE_KEYS = frozenset(KEYS[name] for name in WAKE_BUTTONS)
MAX_PENDING = 8
IR_OFFSET = sx7_controller.WATCHDOG_REQUESTS + 4
IR_STATE = struct.Struct("=II")


def state(link):
    return IR_STATE.unpack(os.pread(link, IR_STATE.size, IR_OFFSET))


def valid(command):
    """A key's code, alone for a tap or with HOLD."""
    return command[:1] in KEYS.values() and command[1:] in (b"", HOLD)


def send_frame(link, command):
    """Issue a single new frame to the C52, never overwrite an unfinished one."""
    if not valid(command):
        raise ValueError("Unknown infrared command")
    previous, complete = state(link)
    if previous != complete:
        return None
    request = ((previous + 256) & 0x7fffff00) | command[0]
    if command[1:]:
        request |= 0x80000000
    if os.pwrite(link, struct.pack("=I", request), IR_OFFSET) != 4:
        raise OSError("Incomplete infrared request")
    return request


def receive(channel):
    try:
        return channel.recv(3)  # Reject oversized SOCK_SEQPACKET messages too.
    except BlockingIOError:
        return None
    except ConnectionResetError:
        return b""


class Remote:
    """Serialize clicks. A completed transmission does not imply a UI action."""

    def __init__(self, channel):
        self.channel = channel
        self.channel.setblocking(False)
        self.queue = deque()
        self.ready = self.standby = self.busy = self.failed = False
        self.transmitted = 0

    def submit(self, name, hold=False):
        if name not in COMMANDS or len(self.queue) >= MAX_PENDING:
            return False
        command = COMMANDS[name][:1] + HOLD if hold else COMMANDS[name]
        if self.queue and (len(command) > 1 or any(len(key) > 1 for key in self.queue)):
            return False
        if not self.ready and not (self.standby and COMMANDS[name] in WAKE_KEYS and not self.queue):
            return False
        self.queue.append(command)
        self.poll()
        return True

    def disconnect(self):
        self.ready = self.standby = self.busy = False
        self.queue.clear()
        self.channel.close()

    def poll(self):
        if self.channel.fileno() < 0:
            return
        message = receive(self.channel)
        if message == TRANSMITTED and self.busy:
            self.queue.popleft()
            self.busy = False
            self.transmitted += 1
        elif message in (READY, WAIT, FAILED, STANDBY):
            self.ready = message == READY
            self.standby = message == STANDBY
            self.failed = message == FAILED
            if not self.ready:
                self.busy = False
                self.queue.clear()
        elif message is not None:
            self.disconnect()
            return
        if (self.ready or self.standby) and self.queue and not self.busy:
            try:
                self.channel.send(self.queue[0])
                self.busy = True
            except BlockingIOError:
                pass
            except ConnectionError:
                self.disconnect()


class Transmitter:
    """Send complete NEC frames through the demodulated input on P3.2."""

    def __init__(self, channel):
        self.channel = channel
        self.channel.setblocking(False)
        self.state = WAIT
        self.request = self.sent_at = None

    def status(self, state):
        if state != self.state:
            self.channel.send(state)
            self.state = state

    def poll(self, link, seconds, ready, *, standby=False):
        message = receive(self.channel)
        if message == b"" or (message is not None and not valid(message)):
            return False
        target = STANDBY if standby else READY if ready else WAIT
        if target == WAIT or (self.state in (READY, STANDBY) and self.state != target):
            # Drop stale clicks on both edges of a power transition. The C52
            # finishes any in-flight waveform before a new state is enabled.
            self.request = None
            self.status(WAIT)
            return True
        if self.state == WAIT:
            previous, complete = state(link)
            if previous == complete:
                self.status(target)
        elif self.request is not None:
            _, complete = state(link)
            if complete == self.request:
                self.request = None
                self.channel.send(TRANSMITTED)
            elif seconds - self.sent_at > (36 if self.request & 0x80000000 else 8):
                # Never repeat an uncertain key. The controller could already
                # have passed the key to the application before the timeout.
                self.request = None
                self.status(FAILED)
        elif message is not None:
            if self.state != READY and not (self.state == STANDBY and message[:1] in WAKE_KEYS):
                return False
            self.request = send_frame(link, message)
            if self.request is None:
                return False
            self.sent_at = seconds
        return True
