# SPDX-License-Identifier: GPL-2.0-or-later
"""Unencrypted HDMI source timings for the M60-D1.

The port menus describe the factory EDIDs. Matching an advertised timing
does not imply that a receiver locked, the stock driver accepted the
timing, or the panel displayed it. The receiving devices own those states.
"""

from dataclasses import dataclass
from fractions import Fraction
import os
from pathlib import Path
import struct

from . import media, profile, sx7a_format


@dataclass(frozen=True)
class Timing:
    code: int
    khz: int
    width: int
    height: int
    hfront: int
    hsync: int
    hback: int
    vfront: int
    vsync: int
    vback: int
    flags: int

    @property
    def interlaced(self):
        return bool(self.flags & 1)

    @property
    def total(self):
        cols = self.width + self.hfront + self.hsync + self.hback
        rows = self.vfront + self.vsync + self.vback
        return cols, self.height + (2 * rows + 1 if self.interlaced else rows)

    @property
    def image_width(self):
        return self.width // 2 if self.code in (6, 7, 21, 22) else self.width

    @property
    def target_band(self):
        """Byte offset and length of all rows sx7a_move_target can modify."""
        stride = self.image_width * 4
        top = (self.height // 4) & ~1
        rows = 16 * ((self.height // 128) & ~1)
        return top * stride, rows * stride

    @property
    def resolution(self):
        return f"{self.image_width} × {self.height}{'i' if self.interlaced else 'p'}"

    @property
    def name(self):
        if self.code >= 240:
            return "GTF"
        if self.code >= 128:
            return f"DMT {self.code - 128:02X}"
        return f"VIC {self.code}"

    @property
    def aspect(self):
        if self.code in (1, 2, 6, 17, 21) or 128 <= self.code < 240:
            return "4:3"
        return "256:135" if self.width == 4096 else "16:9"


def _timings():
    table = Path(__file__).resolve().parents[1] / "hardware/lumo-timings.h"
    for line in table.read_text(encoding="ascii").splitlines():
        if line.startswith("SX7A_TIMING("):
            yield Timing(*map(int, line.removeprefix("SX7A_TIMING(").removesuffix(")").split(",")))


TIMINGS = {mode.code: mode for mode in _timings()}
# Alternate clock families of the CTA video timings. The 480-line
# entries already have their fractional-rate clocks in the table.
ALTERNATE = frozenset((1, 2, 3, 4, 5, 6, 7, 16, 32, 34, 63, 93, 95, 97, 98, 100, 102))
UHD_FAST = frozenset((96, 97, 101, 102))
COLORS = ("RGB", "YCbCr 4:2:2", "YCbCr 4:4:4", "YCbCr 4:2:0")
# Established timing bits in EDID bytes 35 and 36, followed by the two
# 1920 × 1080 standard timings extracted by the controller and converter.
PC_BITS = {134: 2, 137: 0, 138: 15, 139: 14, 144: 11, 145: 10, 146: 9, 240: 16, 241: 17}


@dataclass(frozen=True)
class Signal:
    mode: Timing
    alternate: bool = False
    color: int = 0

    @property
    def word(self):
        """Single atomic source selection, shared with lumo-source.h."""
        return 0x8000 | (self.color << 9) | (self.alternate << 8) | self.mode.code

    @property
    def pixels(self):
        hz = self.mode.khz * 1000
        if not self.alternate:
            return Fraction(hz)
        if self.mode.code == 1:
            return Fraction(25_200_000)
        if self.mode.code in (2, 3, 6, 7):
            return Fraction(27_027_000)
        return Fraction(hz * 1000, 1001)

    @property
    def tmds(self):
        return self.character_rate(8)

    def character_rate(self, depth):
        """TMDS characters per second for a color depth."""
        if depth not in (8, 10):
            raise ValueError("Choose 8 or 10 bits")
        # 4:2:2 uses fixed 12-bit packing. 4:2:0 halves the pixel rate.
        if self.color == 1:
            return self.pixels
        return self.pixels * depth / (16 if self.color == 3 else 8)

    @property
    def hz(self):
        """Field rate for interlace, frame rate for progressive."""
        cols, rows = self.mode.total
        return self.pixels * (2 if self.mode.interlaced else 1) / (cols * rows)

    @property
    def rate(self):
        value = f"{float(self.hz):.3f}".rstrip("0").rstrip(".")
        return f"{value} Hz"

    def matches_avi(self, packet):
        """Check the encoding, video code, aspect and pixel repetition independently."""
        m = self.mode
        return bool(packet and packet.get("valid") and packet["color"] == self.color
                    and packet["vic"] == (m.code if m.code < 128 else 0)
                    and packet["aspect"] == {"4:3": 1, "16:9": 2, "256:135": 0}[m.aspect]
                    and packet["repeat"] == m.width // m.image_width - 1)

    @property
    def sampling(self):
        """RGB and YCbCr 4:4:4 both retain full horizontal and vertical detail."""
        return ("4:4:4", "4:2:2", "4:4:4", "4:2:0")[self.color]

    def offer(self, caps, *, depth=8):
        """Compare a manual injection with the profile currently on the wire."""
        clock = self.character_rate(depth)
        if not caps:
            return "EDID unavailable"
        code = self.mode.code
        if code >= 128:
            listed = caps["pc"] & (1 << PC_BITS[code])
        else:
            listed = caps["y420" if self.color == 3 else "vic"] & (1 << code)
        if not listed:
            return "Forced · Mode absent from EDID"
        if (self.color == 1 and not caps["y422"]) or (self.color == 2 and not caps["y444"]):
            return "Forced · Encoding absent from EDID"
        if depth == 10:
            if code == 1:
                return "VIC 1 is 8-bit only"
            flag = ("rgb10", None, "y444_10", "y420_10")[self.color]
            if flag and not caps.get(flag):
                return "10-bit depth unconfirmed"
        if not caps["clock"]:
            return "EDID clock limit unknown"
        if clock > caps["clock"] * 1_000_000:
            return f'Forced · {caps["clock"]} MHz EDID limit'
        if clock > 340_000_000 and not caps["scdc"]:
            return "Forced · No SCDC in EDID"
        if depth == 10 and self.color == 1:
            return "4:2:2 packing fits"
        return "Advertised"

    def link_report(self, caps, kind=sx7a_format.HDMI):
        """Independent source, link budget and static sink declarations."""
        depth = 10 if kind in sx7a_format.HDR else 8
        name = ("8-bit SDR", "10-bit HDR10", "8-bit DVI", "10-bit HLG")[kind]
        lines = [f"{COLORS[self.color]} · {name}",
                 f"TMDS {float(self.character_rate(depth) / 1_000_000):.3f} MHz · {self.offer(caps, depth=depth)}"]
        if caps:
            budget = self.offer(caps, depth=10).removeprefix("Forced · ")
            rate = float(self.character_rate(10) / 1_000_000)
            lines.append(f"10-bit check {rate:.3f} MHz · {budget}")
            hdr = [label for key, label in (("pq", "PQ"), ("hlg", "HLG"), ("hdr_type1", "type 1"))
                   if caps.get(key)]
            lines.append("HDR in EDID  " + (", ".join(hdr) or "None reported"))
        return lines


def _signals(port):
    # Port numbers in the harness start at zero. Use the union of the
    # legacy and extended EDIDs. The legacy 300 MHz clock limit still
    # matters when comparing against the active EDID.
    for code, mode in TIMINGS.items():
        if port == 4 and code in (6, 7, 21, 22):
            continue
        colors = (0, 1, 2)
        if code in UHD_FAST:
            colors = (0, 1, 2, 3) if port == 0 else (3,)
        for alt in range(2 if code in ALTERNATE else 1):
            for color in colors:
                yield Signal(mode, bool(alt), color)


SOURCES = tuple({signal.word: signal for signal in _signals(port)} for port in range(5))
DEFAULT = Signal(TIMINGS[16]).word


def pattern_sampling(pixels, mode):
    """Inspect native chart pixels before desktop scaling, without the requested encoding.

    Check registration and single-pixel luma first. Each of the last two
    strips alternates green with red or blue at nearly constant luma.
    In the reference decoder a shared chroma sample puts both neighbours
    near half intensity. A blank or blurred image must not pass as 4:2:0.
    """
    w, h = mode.image_width, mode.height
    if not pixels or len(pixels) != w * h * 4:
        return None
    white, black = b"\xff" * 4, b"\0\0\0\xff"
    pitch = w * 4
    if not all(pixels[i:i + 4] == white for i in (0, pitch - 4, pitch * (h - 1), pitch * h - 4)):
        return None

    def pair(x, y, vertical):
        p = (y & ~1) * pitch + (x & ~1) * 4
        q = p + (pitch if vertical else 4)
        return pixels[p:p + 4], pixels[q:q + 4]

    red, blue = w * 7 // 16, w * 7 // 8
    for x, vertical in ((red, False), (blue, True)):
        if pair(x, h * 11 // 16, vertical) != (black, white):
            return None
    detail = []
    green = (76, 26) if h > 576 else (128, 49)
    for y, vertical in ((h * 13 // 16, False), (h * 29 // 32, True)):
        values = []
        for x, channel, level in ((red, 2, green[0]), (blue, 0, green[1])):
            a, b = pair(x, y, vertical)
            if a[3] != 255 or b[3] != 255 or max(a[2 - channel], b[2 - channel]) > 2:
                return None
            if a[channel] <= 2 and b[channel] >= 253 and abs(a[1] - level) <= 2 and b[1] <= 2:
                values.append(True)
            elif all(126 <= p[channel] <= 130 and abs(p[1] - level // 2) <= 2 for p in (a, b)):
                values.append(False)
            else:
                return None
        if values[0] != values[1]:
            return None
        detail.append(values[0])
    return {(True, True): "4:4:4", (False, True): "4:2:2", (False, False): "4:2:0"}.get(tuple(detail))


class Monitor:
    """One converter raster, separate from the OSD and guest memory.

    A generation identifies a continuous lock. A publication identifies
    a complete picture within it. Motion is opt-in for each generator.
    """

    NAME = "sx7pattern"
    MIB = 34
    OFFSET = 4096
    HEADER = struct.Struct("<II")
    STATUS = struct.Struct("<IIIQ")  # generation, key, publication, receiver picture

    def __init__(self, fd):
        media.writable_path(fd, self.NAME, self.MIB * profile.MIB)
        self.fd = fd
        self.moving = 0

    def motion(self, port, enabled):
        """Set only the generator mask. The converter owns all pixels."""
        if type(port) is not int or not 0 <= port < len(SOURCES) or type(enabled) is not bool:
            raise ValueError("Invalid motion control")
        mask = self.moving | (1 << port) if enabled else self.moving & ~(1 << port)
        self._write_motion(mask)
        self.moving = mask

    def restore_motion(self):
        """Reapply host cable settings after the processor-owned raster is cleared."""
        self._write_motion(self.moving)

    def _write_motion(self, mask):
        if os.pwrite(self.fd, mask.to_bytes(4, "little"), self.STATUS.size) != 4:
            raise OSError("Incomplete motion control")

    def status(self):
        """None means a transient write. A zero generation means a cover."""
        values = self.STATUS.unpack(os.pread(self.fd, self.STATUS.size, 0))
        return None if values[2] & 1 else values

    def read(self, port, word, *, expected=None, target_only=False):
        """Copy a complete raster, or just the moving band within one lock."""
        if not 0 <= port < len(SOURCES) or word not in SOURCES[port]:
            return None
        mode = SOURCES[port][word].mode
        offset, size = mode.target_band if target_only else (0, mode.image_width * mode.height * 4)
        status = self.status()
        if status is None or (expected is not None and status != expected):
            return None
        if not status[0] or status[1] != (((port + 1) << 16) | word):
            return None
        data = os.pread(self.fd, size, self.OFFSET + offset)
        if len(data) == size and self.status() == status:
            return data
        return None
