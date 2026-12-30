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
SX7A_LATCHED_HD_STRIDE = 0x5008
SX7A_LOGO_AREA = 0x33000000
SX7A_OSD = 0x09500000
OVERLAY_BUFFER = 0x26a7b300
PANEL_SIZE = (3840, 2160)
PANEL_ORIGIN = (256, 12)
HD_SIZE = (1280, 720)
HD_ROW = HD_SIZE[0] * 4
HD_BYTES = HD_ROW * HD_SIZE[1]
HD_SLOT = 2  # Profile 488 overlay only, see SX7A_OVERLAY_720 in lumo-flip.h.
STARTUP_SIZE = (480, 270)
STARTUP_BYTES = STARTUP_SIZE[0] * STARTUP_SIZE[1] * 4
STARTUP_OFFSET = SX7A_LOGO_AREA + 16
# Host observations from frcx_report(). The palette covers the video input
# underneath the graphics planes. Screen power applies to the whole panel.
FRCX_COUNT = 12288
FRCX_COVER = FRCX_COUNT + 28
FRCX_SCREEN = FRCX_COUNT + 32 + 64 * 12
SCREEN_OFF, MAIN_LOST = 1, 2  # hardware/lumo-frcx.h
FRCX_PALETTE = (None, None, "#000000", "#ffffff", "#ff0000", "#00ff00", "#0000ff")
FRCX_COLORS = dict(zip(FRCX_PALETTE[2:], ("black", "white", "red", "green", "blue"), strict=True))
# Keep these in enum order from SX7Stage in lumo-draw.h.
GPU_STAGES = ("MMU", "batch", "command", "state", "shader", "uniforms", "texture",
              "vertex", "topology", "render", "writeback")
# Preserve the existing 32-bit counters. The two aligned totals at
# 0x6350 are pixel-processor writes and estimated 2D surface traffic.
GPU_TOTALS = struct.Struct(f"<{8 + len(GPU_STAGES)}I4xQQ")
# GPU_TIME_PAGE of lumo-gpu-time.h: jobs, their time on the TV in ns, the same
# for pixel jobs, the longest job, jobs that this computer finished late, and
# by how much at most.
GPU_TIME = struct.Struct("<7Q")
# Eight complete rows. Compare in chunks to avoid allocating a second
# 1080p page or scanning each pixel in Python.
BLACK_ROWS = b"\0\0\0\xff" * (display.WIDTH * 8)


def graphics_activity(video: int) -> dict:
    """Display events and completed raster passes, independent of the active image."""
    data = os.pread(video, GPU_TOTALS.size, 0x6300)
    if len(data) != GPU_TOTALS.size:
        raise ValueError("Incomplete GPU counters")
    *totals, written, transferred = GPU_TOTALS.unpack(data)
    jobs, spent, _, _, longest, late, latest = GPU_TIME.unpack(os.pread(video, GPU_TIME.size, 0x92000))
    rejected = {stage: n for stage, n in zip(GPU_STAGES, totals[6:-2], strict=True) if n}
    return dict(flips=tuple(word >> 2 for word in switches(video)),
                passes=totals[1], clears=totals[0], rectangles=totals[2],
                triangles=totals[3], combined=totals[4], programs=totals[5], rejected=rejected,
                blits=totals[-2], blit_rejections=totals[-1],
                gpu_write_bytes=written, blit_bytes=transferred, gpu_jobs=jobs, gpu_ns=spent,
                gpu_longest_ns=longest, gpu_late=late, gpu_late_ns=latest)


def layer_status(primary: bytes | None, overlay: bytes | None, *, direct=False) -> str:
    """Name the layer that decides what a viewer sees, once per change.

    An opaque black page hides everything below it. Transparent pages leave
    the input visible. The converter adds the primary plane to the finished
    main picture, which already contains the overlay. On the direct path
    both share the main mixer and the overlay is on top.
    """
    def black(pixels):
        # Only a complete opaque page can hide an entire layer below it.
        return (pixels is not None and len(pixels) in (display.SIZE, HD_BYTES) and
                all(pixels.startswith(BLACK_ROWS, start)
                    for start in range(0, len(pixels), len(BLACK_ROWS))))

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


def converter_output(video: int) -> tuple[bool, str | None, bool]:
    """Panel off, video fill and loss of the main chip's signal, sampled together."""
    cover = os.pread(video, 4, FRCX_COVER)
    screen = os.pread(video, 4, FRCX_SCREEN)
    if len(cover) != 4 or len(screen) != 4:
        raise ValueError("Incomplete converter output")
    index = cover[0]  # Remaining bytes count requests, including repeated colors.
    color = FRCX_PALETTE[index] if index < len(FRCX_PALETTE) else None
    state = int.from_bytes(screen, "little")
    if state == MAIN_LOST:
        return False, "#000000", True
    return state == SCREEN_OFF, color, False


def switches(video: int) -> tuple[int, int]:
    """Two host-only words. Each combines a 30-bit switch counter and the latched slot number."""
    data = os.pread(video, 8, 0)
    if len(data) != 8:
        raise ValueError("Incomplete display counter")
    return struct.unpack("<2I", data)


def _hd_overlay(secondary, frcx_panel, switch):
    return secondary and frcx_panel == 39 and switch is not None and switch & 3 == HD_SLOT


def _dynamic_page(address, size=display.SIZE, *, secondary=True):
    """Match sx7b_slot's alignment and bounds for M60-D1 pages."""
    lowest = SX7A_BUFFERS[-1] + display.SIZE if secondary else SX7A_BUFFERS[0]
    return address % 64 == 0 and address >= lowest and address + size <= SX7A_LOGO_AREA


def _apart(queued, latched, size, secondary):
    """Whether drawing the queued page leaves the latched one alone.

    That is certain for two pages without a common byte. Lumo also moves
    a finished primary picture by whole rows, one switch per refresh, and
    then both have most of their rows in common.
    """
    far = abs(queued - latched)
    return far >= size or (not secondary and far > 0 and far % display.PITCH == 0)


def selected(bus: int, switch: int | None = None, *, secondary=False, frcx_panel=None, video=None) -> int | None:
    """Return the acknowledged address for a complete scanout descriptor."""
    page = _selection(bus, switch, secondary=secondary, frcx_panel=frcx_panel, video=video)
    return page[0] if page is not None else None


def _selection(bus, switch, *, secondary, frcx_panel, video):
    """Return the latched address and byte span, including any row padding."""
    table = display.PLANE + (0x800 if secondary else 0)
    buffers = (OVERLAY_BUFFER,) if secondary else BUFFERS
    targets = (PANEL_SIZE,)
    latched = None
    hd = _hd_overlay(secondary, frcx_panel, switch)
    size = display.SIZE
    if hd:
        if video is None:
            return None
        word = os.pread(video, 4, SX7A_LATCHED_HD_STRIDE)
        stride = int.from_bytes(word, "little")
        if len(word) != 4 or stride not in (HD_ROW, display.PITCH):
            return None
        size = stride * HD_SIZE[1]
    if frcx_panel is not None:
        if frcx_panel not in (39, 0xff) or switch is None:
            return None
        buffers = SX7A_BUFFERS
        if frcx_panel == 39:
            if not secondary:
                table = SX7A_OSD
            if secondary or switch & 3 == 3:
                # EGL can alternate allocations under the same slot number.
                # Require the acknowledged address for this specific plane.
                if video is None:
                    return None
                word = os.pread(video, 4, SX7A_LATCHED_OVERLAY if secondary else SX7A_LATCHED_PRIMARY)
                if len(word) != 4:
                    return None
                latched = int.from_bytes(word, "little")
                if not _dynamic_page(latched, size, secondary=secondary):
                    return None
                buffers = (latched,) if secondary else (*SX7A_BUFFERS, latched)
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
    if latched is not None and (registers[2] >> 28 != 12 or registers[:2] != registers[20:22]
                                or registers[4] != registers[18]
                                or (registers[0] & 65535, registers[1] & 65535) != (PANEL_ORIGIN if secondary else (0, 0))):
        return None
    addr = (registers[2] & 0x0fffffff) << 4
    target = registers[0] >> 16, registers[1] >> 16
    if target not in targets or registers[22] << 4 != addr:
        return None
    if hd:
        scale = 0x02ab02aa if target[0] == 1920 else 0x01550155
        if (registers[12] != (1280 << 16 | 720) or registers[4] != (0x01400000 | stride // 16)
                or registers[5] != scale):
            return None
    elif registers[12] != (1920 << 16 | 1080) or registers[4] != 0x01e001e0:
        return None
    if latched is not None and registers[8] == 0x800117:
        # At one exchange per refresh, the live table can describe the
        # next request almost all the time. The mixer still scans the
        # last acknowledged page. Only use it while nobody draws into it.
        # stable_plane rechecks the address and generation after the copy.
        expected = (HD_SLOT if hd else 1) if secondary else 3
        if (switch & 3 != expected or not _dynamic_page(addr, size, secondary=secondary)
                or not _apart(addr, latched, size, secondary)):
            return None
        return latched, size
    if addr not in buffers:
        return None
    if switch is None:
        # The original recovery build keeps the request bit asserted after a flip.
        if not registers[8] & 0x100:
            return None
    elif registers[8] != 0x800017 or switch & 3 != (HD_SLOT if hd else buffers.index(addr) + 1):
        return None
    return addr, size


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
    page = _selection(guest.bus, switch, frcx_panel=frcx_panel, secondary=secondary, video=video)
    if page is None:
        return None
    address, size = page
    frame = _pixels(guest.ram, address, size, pages if frcx_panel is not None else None, previous)
    if frame is None:
        return None
    if (_selection(guest.bus, switch, frcx_panel=frcx_panel, secondary=secondary, video=video) != page
            or (switch is not None and switches(guest.video)[index] != switch)):
        return None
    if size not in (display.SIZE, HD_BYTES):
        # Both reads covered the same padded span. Expose active pixels
        # only, so the viewer cannot sample an unused column from RAM.
        view = memoryview(frame)
        frame = b"".join(view[y:y + HD_ROW] for y in range(0, size, display.PITCH))
        if frame == previous:
            return previous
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
