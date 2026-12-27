# SPDX-License-Identifier: GPL-2.0-or-later
"""Follow the ARM's graphics mixer through the host's copy of its registers.

`Visibility` captures the guest's two graphics planes and tells an overlay
that the guest has hidden from one that it never enabled. `History` writes a
line for the event list when the planes over HDMI 1 or 5 settle in a new
state, with what changed since the last state of that port. `controls` and
`gate_activity` supply the board monitor. Reads never reach a guest
register. A sample taken while the guest changes something is dropped.
sim/desktop.py owns one `History` per board.
"""

import os
import struct
from typing import NamedTuple

from . import sx7_display, sx7a_cables as cables, sx7b_display as planes


OVERLAY = sx7_display.PLANE + 0x800
BLENDER = sx7_display.PLANE + 0x1800
OUTSIDE_ALPHA = 0x09560034
POST_BLEND = 0x09a0015c
SECOND_BLEND = 0x09560270
GATE_REPORT = 0x6a00
GATE_WORDS = struct.Struct("<4s9I")
GATE_WRITERS = ("ARM", "Display", "AV")


class GateActivity(NamedTuple):
    global_writes: int
    local_writes: int
    both_on: int
    both_off: int
    full_on: int
    full_off: int
    full_global: int
    full_local: int


def gate_activity(video):
    """Cumulative writes and transitions, including changes between polls."""
    rows = {}
    data = os.pread(video, len(GATE_WRITERS) * 64, GATE_REPORT)
    for index, cpu in enumerate(GATE_WRITERS):
        start = 64 * index
        if len(data) >= start + GATE_WORDS.size and data[start:start+4] == b"GAT1":
            # Current gates are sampled separately around scanout, never
            # inferred from any one writer's last request or counters.
            rows[cpu] = GateActivity(*GATE_WORDS.unpack_from(data, start)[2:])
    return rows


class Plane(NamedTuple):
    global_on: bool
    local_on: bool
    source: int
    inside: bool
    outside: bool | None
    opacity: int | None
    color_key: bool = False
    local_key_bit: bool = False
    post_alpha: bool | None = None

    @property
    def alpha(self):
        if self.outside is None:
            return "inside" if self.inside else "inside off"
        return ("neither", "inside", "outside", "both")[self.inside + 2 * self.outside]

    @property
    def override(self):
        return "off" if self.opacity is None else str(self.opacity)

    @property
    def key_request(self):
        # Keep the external request and local bit separate. Both can be
        # clear before the guest has programmed any key.
        source = "Post key" if self.source == 2 else "Color key"
        return f"{source:<14}{int(self.color_key)} · local bit {int(self.local_key_bit)}"


class Controls(NamedTuple):
    direct: bool
    primary: Plane
    overlay: Plane


def _read(bus, offset, size):
    data = os.pread(bus, size, offset)
    if len(data) != size:
        raise ValueError("Incomplete plane controls")
    return data


def _controls(bus, mixer, overlay):
    """Profile 488 driver plane IDs 0 (direct), 1 (overlay) and 2 (converter)."""
    direct = planes.direct_path(bus)
    primary = _read(bus, sx7_display.PLANE if direct else planes.SX7A_OSD, 0x68)
    outside = int.from_bytes(_read(bus, OUTSIDE_ALPHA, 4), "little")
    post = _read(bus, POST_BLEND, 1)[0]

    def decode(index, data):
        # SetOSDAlphaBlendingMode indexes the outside enable by the source
        # selector, not by plane ID. ID 2 can also use an independent blender.
        source = (data[0x2c] >> 1) & 3
        external = None if index == 2 else bool(outside & (1 << (12 + source)))
        # The group 215 display module is loaded with post_blend=1.
        # prolx_get_colorkey indexes by source, whereas the independent
        # alpha enable in SetOSDAlphaBlendingMode uses the plane ID.
        if source < 2:
            key = outside & (1 << (24 if source == 0 else 30))
        elif source == 2:
            key = post & 2
        else:
            key = _read(bus, SECOND_BLEND, 1)[0] & 8
        # prolx_set_flashopaque leaves the old byte in place on disable.
        opacity = data[0x64] if data[0x37] & 2 else None
        return Plane(bool(mixer[3] & (1 << index)), bool(data[0x40] & 4),
                     source, bool(data[0x29] & 4), external, opacity, bool(key),
                     bool(data[0x2c] & 1), bool(post & 4) if index == 2 else None)

    return Controls(direct, decode(0 if direct else 2, primary), decode(1, overlay))


def controls(bus):
    """Sampled requests only. Reading the host mirror never issues guest MMIO."""
    return _controls(bus, _read(bus, BLENDER, 4), _read(bus, OVERLAY, 0x68))


class Gates(NamedTuple):
    global_on: bool
    local_on: bool
    direct: bool
    primary_global: bool
    primary_local: bool


def gates(board):
    """Profile 488 prolx_is_plane_open reads bits 25 and 26 of the same word."""
    enabled = _read(board.bus, BLENDER, 4)[3]
    direct = planes.direct_path(board.bus)
    return Gates(bool(enabled & 2), bool(_read(board.bus, OVERLAY + 0x40, 4)[0] & 4),
                 direct, bool(enabled & 4),
                 not direct and bool(_read(board.bus, planes.SX7A_OSD + 0x40, 4)[0] & 4))


class Visibility:
    """An untouched register mirror cannot distinguish reset from an explicit hide."""

    def __init__(self):
        self.enabled_seen = False
        self.hidden = False
        self.waiting = None

    def capture(self, board, previous):
        before = gates(board)
        flips = planes.switches(board.video)
        layers, self.waiting = planes.capture_layers(board, previous)
        if layers is None and planes.switches(board.video) != flips:
            # A refresh interrupted the read. Start both planes again at
            # the new edge, once, without waiting for the next Qt poll.
            layers, self.waiting = planes.capture_layers(board, previous)
        if layers is None:
            return None
        if gates(board) != before:
            self.waiting = "overlay controls"
            return None
        # Leave the startup logo and direct path alone. The two show writes
        # can straddle a poll. Only suppress a surface when both bits agree.
        if before.direct or not layers[1] or len(layers[1]) not in (sx7_display.SIZE, planes.HD_BYTES):
            self.enabled_seen = False
            self.hidden = False
            return layers, False
        if before.global_on and before.local_on:
            self.enabled_seen = True
        # A converter primary can be open before the first full secondary
        # page is submitted. Bit 26 in that same status word, the local
        # enable and a valid latched primary distinguish this from reset.
        # Never decide visibility from the contents of either surface.
        primary_open = layers[0] is not None and before.primary_global and before.primary_local
        self.hidden = (self.enabled_seen or primary_open) and not before.global_on and not before.local_on
        return layers, self.hidden


class Sample(NamedTuple):
    picture: tuple
    switches: tuple
    address: bytes
    descriptor: bytes
    mixer: bytes
    controls: Controls


def sample(board, picture):
    """Read the host register mirror only. Never issue a guest MMIO transaction."""
    if not picture or picture[0] not in (1, 5):
        return None
    port, source = picture
    route, _, active = cables.ROUTING.unpack(os.pread(board.video, cables.ROUTING.size, cables.FRC))
    if route != (6 if port == 5 else 5) or active != (port << 16 | source):
        return None
    if (os.pread(board.video, 1, planes.FRCX_COVER) != bytes([1])
            or os.pread(board.video, 4, planes.FRCX_SCREEN) != bytes(4)):
        return None
    switches = planes.switches(board.video)
    if (switches[1] & 3) not in (0, 1, planes.HD_SLOT):
        return None
    address = os.pread(board.video, 4, planes.SX7A_LATCHED_OVERLAY)
    if len(address) != 4 or bool(switches[1] & 3) != any(address):
        return None
    descriptor = _read(board.bus, OVERLAY, 0x68)
    mixer = bytearray(_read(board.bus, BLENDER, 0x100))
    # Exclude VBlender IRQ mask/clear and status. Other words are observations
    # only. A changed word does not establish priority, opacity or visibility.
    mixer[0x0c:0x10] = mixer[0x20:0x24] = bytes(4)
    return Sample(picture, switches, address, descriptor[:0x5c], bytes(mixer),
                  _controls(board.bus, mixer, descriptor))


def changes(old, new):
    fields = []
    if old.switches[1] != new.switches[1]:
        fields.append("flip")
    if old.address != new.address:
        fields.append("address")
    if old.descriptor != new.descriptor:
        fields.append("descriptor")
    if old.controls.primary != new.controls.primary:
        fields.append("primary controls")
    if old.controls.overlay != new.controls.overlay:
        fields.append("overlay controls")
    offsets = [f"+{i:02x}" for i in range(0, len(old.mixer), 4)
               if old.mixer[i:i+4] != new.mixer[i:i+4]]
    if offsets:
        fields.append("mixer " + " ".join(offsets[:6]) + (" …" if len(offsets) > 6 else ""))
    return ", ".join(fields) or "same flip, address, descriptor and mixer words"


class History:
    """Keep metadata only. The renderer already holds the previous pair of images."""

    def __init__(self):
        self.visibility = Visibility()
        self.pending = self.reported = None
        self.last_by_port = {}
        self.compared = False

    def disconnect(self):
        self.pending = self.reported = None

    def observe(self, board, before, layers, previous):
        if before is None:
            self.disconnect()
            return
        if layers is None or before != sample(board, before.picture):
            self.pending = None
            return
        pending, self.pending = self.pending, before
        if pending != before or layers != previous:
            self.compared = False
            return
        if self.compared:
            return
        self.compared = True
        primary, overlay = layers
        kind = planes.layer_status(None, overlay) if overlay else "Overlay off"
        if kind == "Transparent graphics":
            kind = "Overlay clear"
        primary_kind = planes.layer_status(primary, None) if primary else "Primary off"
        if primary_kind == "Transparent graphics":
            primary_kind = "Primary clear"
        # Report stable mixer changes even if both pixel classifications persist.
        # A flip alone can happen every frame and would flood the event history.
        control = before.controls.overlay
        if control.global_on != control.local_on:
            gate = "mixed"
        elif control.global_on:
            gate = "on"
        else:
            gate = "off" if self.visibility.hidden else "unknown"
        entry = (before.picture, primary_kind, kind, before.mixer, before.controls, gate)
        if entry == self.reported:
            return
        self.reported = entry
        port = before.picture[0]
        summary = (f"HDMI {port} · {primary_kind} · {kind} · overlay flips {before.switches[1] >> 2}"
                   f" · gate {gate} · source {control.source} · alpha {control.alpha} · opacity {control.override}")
        old = self.last_by_port.get(port)
        self.last_by_port[port] = before
        if old and old.picture == before.picture:
            summary += " · " + changes(old, before)
        return summary
