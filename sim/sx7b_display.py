# SPDX-License-Identifier: GPL-2.0-or-later
"""Validate latched graphics pages before displaying guest pixels."""
import os
import struct
import mmap

from . import sx7_display as display

BUFFERS = (0x1f500000, 0x1fce9000)
SX7A_BUFFERS = (0x25700000, 0x25ee9000)
SX7A_LATCHED_OVERLAY = 0x5000  # Host observation word in lumo-flip.h.
SX7A_LATCHED_PRIMARY = 0x5004
SX7A_LOGO_AREA = 0x33000000
SX7A_OSD = 0x09500000
OVERLAY_BUFFER = 0x26a7b300
PANEL_SIZE = (3840, 2160)
PANEL_ORIGIN = (256, 12)
STARTUP_SIZE = (480, 270)
STARTUP_BYTES = STARTUP_SIZE[0] * STARTUP_SIZE[1] * 4
STARTUP_OFFSET = SX7A_LOGO_AREA + 16
# Host observations from frcx_report(). The palette covers the video input
# underneath the graphics planes. Screen power applies to the whole panel.
FRCX_COUNT = 12288
FRCX_COVER = FRCX_COUNT + 28
FRCX_SCREEN = FRCX_COUNT + 32 + 64 * 12
FRCX_PALETTE = (None, None, "#000000", "#ffffff", "#ff0000", "#00ff00", "#0000ff")
FRCX_COLORS = dict(zip(FRCX_PALETTE[2:], ("black", "white", "red", "green", "blue"), strict=True))
# Keep these in enum order from SX7Stage in lumo-draw.h.
GPU_STAGES = ("MMU", "batch", "command", "state", "shader", "uniforms", "texture",
              "vertex", "topology", "render", "writeback")
GPU_TOTALS = struct.Struct(f"<{8 + len(GPU_STAGES)}I")
# Eight complete rows. Compare in chunks to avoid allocating a second
# 1080p page or scanning each pixel in Python.
BLACK_ROWS = b"\0\0\0\xff" * (display.WIDTH * 8)


def graphics_activity(video: int) -> dict:
    """Display events and completed raster passes, independent of the active image."""
    data = os.pread(video, GPU_TOTALS.size, 0x6300)
    if len(data) != GPU_TOTALS.size:
        raise ValueError("Incomplete GPU counters")
    totals = GPU_TOTALS.unpack(data)
    rejected = {stage: n for stage, n in zip(GPU_STAGES, totals[6:-2], strict=True) if n}
    return dict(flips=tuple(word >> 2 for word in switches(video)),
                passes=totals[1], clears=totals[0], rectangles=totals[2],
                triangles=totals[3], combined=totals[4], programs=totals[5], rejected=rejected,
                blits=totals[-2], blit_rejections=totals[-1])


def layer_status(primary: bytes | None, overlay: bytes | None, *, direct=False) -> str:
    """Name the layer that decides what a viewer sees, once per change.

    An opaque black page hides everything below it. Transparent pages leave
    the input visible. The converter adds the primary plane to the finished
    main picture, which already contains the overlay. On the direct path
    both share the main mixer and the overlay is on top.
    """
    def black(pixels):
        # Only a complete opaque page can hide an entire layer below it.
        return (pixels is not None and len(pixels) == display.SIZE and
                all(pixels.startswith(BLACK_ROWS, start)
                    for start in range(0, display.SIZE, len(BLACK_ROWS))))

    def visible(pixels):
        if not pixels:
            return False
        if pixels[3]:
            return True
        alpha = pixels[3::4]
        return alpha.count(0) != len(alpha)

    if direct:
        if black(overlay):
            return "Black overlay"
    elif black(primary):
        return "Black primary"
    elif black(overlay):
        return "Black overlay"  # hides the input, not the graphics above it
    elif visible(primary):
        return "Primary graphics"
    if visible(overlay):
        return "Startup layer" if len(overlay) == STARTUP_BYTES else "Graphics overlay"
    if direct and black(primary):
        return "Black primary"
    if direct and visible(primary):
        return "Primary graphics"
    if primary or overlay:
        return "Transparent graphics"
    return "No graphics selected"


def converter_output(video: int) -> tuple[bool, str | None]:
    cover = os.pread(video, 4, FRCX_COVER)
    screen = os.pread(video, 4, FRCX_SCREEN)
    if len(cover) != 4 or len(screen) != 4:
        raise ValueError("Incomplete converter output")
    index = cover[0]  # Remaining bytes count requests, including repeated colors.
    color = FRCX_PALETTE[index] if index < len(FRCX_PALETTE) else None
    return int.from_bytes(screen, "little") == 1, color


def switches(video: int) -> tuple[int, int]:
    """Two host-only words. Each combines a 30-bit switch counter and the latched slot number."""
    data = os.pread(video, 8, 0)
    if len(data) != 8:
        raise ValueError("Incomplete display counter")
    return struct.unpack("<2I", data)


def selected(bus: int, switch: int | None = None, *, secondary=False, frcx_panel=None, video=None) -> int | None:
    """Accept only completed submissions for the observed scanout slots on each plane."""
    table = display.PLANE + (0x800 if secondary else 0)
    buffers = (OVERLAY_BUFFER,) if secondary else BUFFERS
    targets = (PANEL_SIZE,)
    dynamic = False
    if frcx_panel is not None:
        if frcx_panel not in (39, 0xff) or switch is None:
            return None
        buffers = SX7A_BUFFERS
        if frcx_panel == 39:
            if not secondary:
                table = SX7A_OSD
            dynamic = secondary or switch & 3 == 3
            if dynamic:
                # EGL can alternate allocations under the same slot number.
                # Require the acknowledged address for this specific plane.
                if video is None:
                    return None
                word = os.pread(video, 4, SX7A_LATCHED_OVERLAY if secondary else SX7A_LATCHED_PRIMARY)
                if len(word) != 4:
                    return None
                address = int.from_bytes(word, "little")
                if (address % 64 or address < SX7A_BUFFERS[-1] + display.SIZE
                        or address + display.SIZE > SX7A_LOGO_AREA):
                    return None
                buffers = (address,) if secondary else (*SX7A_BUFFERS, address)
            # The driver scales the overlay to the mixer's active picture.
            targets = ((1920, 1080), PANEL_SIZE) if secondary else ((1920, 1080),)
        elif secondary:
            return None
        else:
            targets = ((1920, 1080), PANEL_SIZE)
    data = os.pread(bus, 0x5c, table)
    if len(data) != 0x5c:
        return None
    registers = struct.unpack("<23I", data)
    if secondary and (switch is None or registers[2] >> 28 != 12):
        return None
    if (dynamic and (registers[2] >> 28 != 12 or registers[:2] != registers[20:22]
                     or registers[4] != registers[18]
                     or (registers[0] & 65535, registers[1] & 65535) != (PANEL_ORIGIN if secondary else (0, 0)))):
        return None
    addr = (registers[2] & 0x0fffffff) << 4
    if ((registers[0] >> 16, registers[1] >> 16) not in targets
            or registers[12] != (1920 << 16 | 1080) or registers[4] != 0x1e001e0
            or addr not in buffers or registers[22] << 4 != addr):
        return None
    if switch is None:
        # The original recovery build keeps the request bit asserted after a flip.
        if not registers[8] & 0x100:
            return None
    elif registers[8] != 0x800017 or switch & 3 != buffers.index(addr) + 1:
        return None
    return addr


def scanout_map(ram: int) -> mmap.mmap:
    """Only the graphics pool and startup pixels, shared read-only across power cycles."""
    start = SX7A_BUFFERS[0]
    return mmap.mmap(ram, STARTUP_OFFSET + STARTUP_BYTES - start, access=mmap.ACCESS_READ, offset=start)


def _pixels(fd, address, size, pages, previous):
    if pages is None:
        frame = os.pread(fd, size, address)
        return frame if len(frame) == size and frame == os.pread(fd, size, address) else None
    start = address - SX7A_BUFFERS[0]
    end = start + size
    if start < 0 or end > len(pages):
        return None
    # The guest can redraw in place. Compare the full range on every poll
    # even when the slot and flip count are unchanged. An exact-size search
    # cannot match the same picture at a different address.
    if previous is not None and len(previous) == size and pages.find(previous, start, end) == start:
        frame = previous
    else:
        frame = pages[start:end]
    return frame if pages.find(frame, start, end) == start else None


def stable_plane(guest, frcx_panel: int | None = None, *, secondary=False,
                 pages: mmap.mmap | None = None, previous=None) -> bytes | None:
    """Confirm a complete page, both addresses and the latched switch before and after two reads."""
    index = int(secondary)
    switch = switches(guest.video)[index] if frcx_panel is not None or secondary else None
    video = guest.video if secondary or frcx_panel == 39 else None
    address = selected(guest.bus, switch, frcx_panel=frcx_panel, secondary=secondary, video=video)
    if address is None:
        return None
    frame = _pixels(guest.ram, address, display.SIZE, pages if frcx_panel is not None else None, previous)
    if frame is None:
        return None
    if (selected(guest.bus, switch, frcx_panel=frcx_panel, secondary=secondary, video=video) != address
            or (switch is not None and switches(guest.video)[index] != switch)):
        return None
    return frame


def direct_path(bus):
    # Mirror sx7b_latch. A pending request alone doesn't enable the converter.
    value, = struct.unpack("<I", os.pread(bus, 4, SX7A_OSD + 0x20))
    return value & ~0x100 == 0


def _startup_selected(bus):
    # Slot 3 on the secondary plane points past a 16-byte header. Accept
    # only the known geometry with both copies of the address in agreement.
    data = os.pread(bus, 0x5c, display.PLANE + 0x800)
    if len(data) != 0x5c:
        return False
    w = struct.unpack("<23I", data)
    return (w[:2] == (0x03c006a0, 0x021c0336)
            and w[2] == (0xc0000000 | STARTUP_OFFSET >> 4)
            and w[22] << 4 == STARTUP_OFFSET and w[4] == 0x00780078
            and w[8] == 0x800017 and w[12] == 0x01e0010e)


def _startup(guest, pages=None, previous=None):
    if not _startup_selected(guest.bus):
        return None
    pixels = _pixels(guest.ram, STARTUP_OFFSET, STARTUP_BYTES, pages, previous)
    if pixels is not None and _startup_selected(guest.bus):
        return pixels
    return None


def capture_layers(guest, previous=None):
    """Return a complete pair or the reason a viewer must retain the previous one."""
    before = switches(guest.video)
    direct = direct_path(guest.bus)
    pages = getattr(guest, "scanout_pages", None)
    old_primary, old_overlay = previous or (None, None)
    primary = overlay = None
    if before[0] & 3:
        primary = stable_plane(guest, 0xff if direct else 39, pages=pages, previous=old_primary)
        if primary is None:
            return None, "primary"
    if before[1] & 3:
        overlay = (_startup(guest, pages, old_overlay) if before[1] & 3 == 3
                   else stable_plane(guest, 39, secondary=True, pages=pages, previous=old_overlay))
        if overlay is None:
            return None, "overlay"
    if direct != direct_path(guest.bus) or switches(guest.video) != before:
        return None, "plane switch"
    return (primary, overlay), None


def stable_layers(guest, previous=None):
    """Capture the pair together. None means retry, (None, None) means blank."""
    return capture_layers(guest, previous)[0]
