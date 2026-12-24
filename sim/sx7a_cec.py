# SPDX-License-Identifier: GPL-2.0-or-later
"""The host's side of the virtual HDMI-CEC devices.

The wire and the devices run in the controller's process
(hardware/lumo-cec.h), on its simulated clock. The host only says which
device is at each HDMI socket, passes on what the user asks of one, and
reads a report. All of it goes through the CEC section of the sx7mcu file,
whose layout is SX7CecLink in hardware/lumo-cec-link.h. tests/sx7a_cec.cpp
pins the offsets.

sim/sx7a_cables.py owns the selection and reads the report with `decode`.
sim/board_monitor.py prints it with `lines`. Message names follow the CEC
specification. A digit key is only called a number, so that a code typed on
the TV's remote does not end up in the monitor.
"""

import os
import struct
from typing import NamedTuple

from .sx7_controller import CLOCK_HZ

SOCKETS = 5
NONE, PLAYER, SOUND_BAR = range(3)
KINDS = ("None", "Playback device", "Sound bar")
PLAY, STANDBY = 1, 2
ON, ACTIVE, SYSTEM_AUDIO, ARC, MUTED = 1, 2, 4, 8, 16
NO_ADDRESS, NOWHERE = 15, 0xffff

HOST = struct.Struct("=3I")  # wanted, request and the last request that was handled
HOST_AT = 66128
LOG = 16
REPORT = struct.Struct("=I" + "6BH" * SOCKETS + "8I" + "Q16s2B6x" * LOG + "4xI")
REPORT_AT = HOST_AT + HOST.size

MESSAGES = {
    0x00: "Feature Abort", 0x04: "Image View On", 0x0d: "Text View On", 0x1a: "Give Deck Status",
    0x1b: "Deck Status", 0x32: "Set Menu Language", 0x36: "Standby", 0x41: "Play", 0x42: "Deck Control",
    0x44: "User Control Pressed", 0x45: "User Control Released", 0x46: "Give OSD Name", 0x47: "Set OSD Name",
    0x64: "Set OSD String", 0x70: "System Audio Mode Request", 0x71: "Give Audio Status",
    0x72: "Set System Audio Mode", 0x7a: "Report Audio Status", 0x7d: "Give System Audio Mode Status",
    0x7e: "System Audio Mode Status", 0x80: "Routing Change", 0x81: "Routing Information", 0x82: "Active Source",
    0x83: "Give Physical Address", 0x84: "Report Physical Address", 0x85: "Request Active Source",
    0x86: "Set Stream Path", 0x87: "Device Vendor ID", 0x89: "Vendor Command", 0x8a: "Vendor Remote Button Down",
    0x8b: "Vendor Remote Button Up", 0x8c: "Give Device Vendor ID", 0x8d: "Menu Request", 0x8e: "Menu Status",
    0x8f: "Give Device Power Status", 0x90: "Report Power Status", 0x91: "Get Menu Language",
    0x9d: "Inactive Source", 0x9e: "CEC Version", 0x9f: "Get CEC Version", 0xa0: "Vendor Command With ID",
    0xa3: "Report Short Audio Descriptor", 0xa4: "Request Short Audio Descriptor", 0xc0: "Initiate ARC",
    0xc1: "Report ARC Initiated", 0xc2: "Report ARC Terminated", 0xc3: "Request ARC Initiation",
    0xc4: "Request ARC Termination", 0xc5: "Terminate ARC", 0xff: "Abort"}
KEYS = {
    0x00: "Select", 0x01: "Up", 0x02: "Down", 0x03: "Left", 0x04: "Right", 0x09: "Root Menu", 0x0a: "Setup Menu",
    0x0b: "Contents Menu", 0x0c: "Favorite Menu", 0x0d: "Exit", 0x2b: "Enter", 0x2c: "Clear", 0x30: "Channel Up",
    0x31: "Channel Down", 0x35: "Display Information", 0x40: "Power", 0x41: "Volume Up", 0x42: "Volume Down",
    0x43: "Mute", 0x44: "Play", 0x45: "Stop", 0x46: "Pause", 0x47: "Record", 0x48: "Rewind", 0x49: "Fast Forward",
    0x4b: "Forward", 0x4c: "Backward", 0x53: "Program Guide", 0x60: "Play Function", 0x64: "Stop Function",
    0x65: "Mute Function", 0x66: "Restore Volume", 0x6b: "Power Toggle", 0x6c: "Power Off", 0x6d: "Power On",
    0x71: "Blue", 0x72: "Red", 0x73: "Green", 0x74: "Yellow", **dict.fromkeys(range(0x20, 0x2a), "Number")}


class Device(NamedTuple):
    kind: int
    address: int
    flags: int
    volume: int
    key: int
    presses: int
    physical: int

    @property
    def registered(self):
        """It has a logical address, so the TV can reach it and it can speak."""
        return bool(self.kind) and self.address != NO_ADDRESS


class Message(NamedTuple):
    at: int
    data: bytes
    accepted: bool


class Report(NamedTuple):
    devices: tuple
    messages: int
    polls: int
    unanswered: int
    errors: int
    lost: int
    retries: int
    failed: int
    log: tuple  # the last messages, oldest first


def _host(link):
    raw = os.pread(link, HOST.size, HOST_AT)
    if len(raw) != HOST.size:
        raise ValueError("Incomplete HDMI-CEC section")
    return HOST.unpack(raw)


def _write(link, value, offset):
    if os.pwrite(link, struct.pack("=I", value), offset) != 4:
        raise ValueError("Incomplete HDMI-CEC request")


def check(kinds):
    if len(kinds) != SOCKETS or not all(type(kind) is int and 0 <= kind < len(KINDS) for kind in kinds):
        raise ValueError("Expected a CEC device or none for each of the five HDMI sockets")


def select(link, kinds):
    """Put one device, or none, at each HDMI socket. Safe to repeat, also on a fresh controller."""
    check(kinds)
    wanted = sum(kind << (4 * i) for i, kind in enumerate(kinds))
    if _host(link)[0] != wanted:
        _write(link, wanted, HOST_AT)


def press_button(link, socket, button):
    """Press PLAY or STANDBY on the device at this socket. False while an earlier press is not done."""
    if type(socket) is not int or not 0 <= socket < SOCKETS or button not in (PLAY, STANDBY):
        raise ValueError("Unknown HDMI-CEC request")
    _, request, handled = _host(link)
    if request != handled:
        return False
    _write(link, (((request >> 8) + 1) << 8 | socket << 4 | button) & 0xffffffff, HOST_AT + 4)
    return True


def decode(report):
    """Name the fields of a complete report that begins and ends with its tag."""
    if report is None:
        return None
    size = len(Device._fields)
    devices = tuple(Device(*report[1 + i * size:1 + (i + 1) * size]) for i in range(SOCKETS))
    at = 1 + SOCKETS * size
    messages, *counts, _ = report[at:at + 8]
    rows = [Message(when, data[:length], bool(accepted)) for when, data, length, accepted in
            (report[at + 8 + i * 4:at + 12 + i * 4] for i in range(LOG))]
    log = tuple(rows[n % LOG] for n in range(max(0, messages - LOG), messages))
    return Report(devices, messages, *counts, log)


def physical(address):
    """The path to a device through the TV's sockets, such as 2.0.0.0."""
    return ".".join(f"{address:04x}")


def describe(message):
    """One message in words, with the operand where it explains what happened."""
    initiator, destination = message.data[0] >> 4, message.data[0] & 15
    people = {0: "TV", NO_ADDRESS: "all"}
    route = f"{'?' if initiator == NO_ADDRESS else people.get(initiator, initiator)}→{people.get(destination, destination)}"
    code, operands = message.data[1], message.data[2:]
    words = [MESSAGES.get(code, f"Message {code:#04x}")]
    if code in (0x82, 0x84, 0x86, 0x70) and len(operands) >= 2:
        words.append(physical(int.from_bytes(operands[:2], "big")))
    elif code == 0x80 and len(operands) >= 4:
        words.append(physical(int.from_bytes(operands[2:4], "big")))
    elif code == 0x00 and operands:
        words.append(f"· {MESSAGES.get(operands[0], f'{operands[0]:#04x}')}")
    elif code == 0x44 and operands:
        words.append(f"· {KEYS.get(operands[0], f'{operands[0]:#04x}')}")
    elif code == 0x90 and operands:
        words.append("· " + ("On", "Standby", "Waking", "Going to standby")[operands[0] & 3])
    elif code in (0x72, 0x7e) and operands:
        words.append("· " + ("Off", "On")[operands[0] & 1])
    elif code == 0x7a and operands:
        words.append(f"· {operands[0] & 127}" + " muted" * (operands[0] >> 7))
    if not message.accepted:
        words.append("· refused")
    return f"{message.at / CLOCK_HZ:.3f} {route} {' '.join(words)}"


def state(device):
    """Where the device stands, on one short line."""
    if device.physical == NOWHERE:
        return "Waiting for hot plug"
    if device.address == NO_ADDRESS:
        return f"{physical(device.physical)} · no logical address yet"
    return f"Address {device.address} · {physical(device.physical)} · " + ("On" if device.flags & ON else "Standby")


def switch(device, flag):
    return "On" if device.flags & flag else "Off"


def lines(report):
    """The board monitor's page: the devices, the wire and its last messages."""
    if report is None:
        return ["Waiting for the controller"]
    text = []
    for socket, device in enumerate(report.devices, 1):
        if not device.kind:
            continue
        text += [f"HDMI {socket} · {KINDS[device.kind]}", state(device)]
        if device.kind == SOUND_BAR:
            text += [f"System audio  {switch(device, SYSTEM_AUDIO)}", f"ARC           {switch(device, ARC)}",
                     f"Volume        {device.volume}" + " · muted" * bool(device.flags & MUTED)]
        else:
            text.append("Active source " + ("Yes" if device.flags & ACTIVE else "No"))
        if device.presses:
            text.append(f"Last key      {KEYS.get(device.key, f'{device.key:#04x}')}")
        text.append("")
    text = text or ["No CEC device connected", ""]
    text += ["Wire", f"Messages      {report.messages:,}", f"Polls         {report.polls:,}",
             f"Unanswered    {report.unanswered:,}", f"Errors        {report.errors:,}",
             f"Lost / again  {report.lost:,} / {report.retries:,}", f"Given up      {report.failed:,}"]
    if report.log:
        text += ["", "Last messages · C52 seconds", *map(describe, report.log)]
    return text
