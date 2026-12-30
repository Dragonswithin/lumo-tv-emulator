# SPDX-License-Identifier: GPL-2.0-or-later
"""Read numbered charts from composed panel pixels. No decoder or Player counters."""

from dataclasses import dataclass, field
import numpy as np

from tools.sideways_clips import BACKGROUND, CLIPS, COLORS, Clip, bits


CORNERS = np.array([[-1, -1], [1, -1], [1, 1], [-1, 1]])
GRAY = np.array([235, 170, 100, 30])
CELLS = np.arange(18) * .025 + .2875
# Dark title card and the six placeholder covers used in the guest USB browser.
MENU = ((21, 41, 54), (46, 66, 115), (33, 85, 101), (96, 68, 119),
        (48, 88, 104), (109, 67, 76), (55, 87, 113))


def _crop(image):
    """Find the sides above the Player bar, then the top. Lumo centers letterboxed video."""
    h, w = image.shape[:2]
    # Look across several rows. A column in a black side bar stays black,
    # even when the transport bar reaches all the way across the panel.
    stripe = image[h // 3:2 * h // 3:max(1, h // 60)]
    columns = np.flatnonzero((stripe.max(axis=2) > 20).mean(axis=0) > .75)
    if len(columns) < w // 6:
        return image
    left, right = columns[0], columns[-1] + 1
    stripe = image[:h // 2, left:right:max(1, w // 80)]
    rows = np.flatnonzero((stripe.max(axis=2) > 20).mean(axis=1) > .75)
    top = rows[0] if len(rows) else 0
    return image[top:h - top, left:right]


def _points(image, xy):
    h, w = image.shape[:2]
    x, y = (np.asarray(xy) * (w, h)).astype(int).T
    return image[y, x, :3].astype(int)


def read(image):
    """Return None for a blank panel or Player UI, a fault for any other unrecognized picture.

    Input is RGB in panel order, including black bars and the guest's graphics.
    Derive orientation from independent gray marks before testing any color.
    """
    sample = image[::8, ::8, :3]
    if np.max(sample) <= 20:
        return None
    chart = _crop(image)
    gray = _points(chart, .5 + CORNERS * .225).mean(axis=1)
    turn = int(gray.argmax())
    mirrored = bool(gray[(turn + 1) % 4] < gray[(turn - 1) % 4])
    values = np.roll(gray, -turn)
    if mirrored:
        values = values[[0, 3, 2, 1]]
    if np.max(abs(values - GRAY)) > 26:
        # Title, opening, seeking and return pages have a dark blue
        # background. Allow black between pages. Never ignore a damaged
        # chart just because its individual marks are hard to read.
        rgb = sample.astype(int)
        base = (np.max(abs(rgb - (9, 22, 31)), axis=2) < 7) | (np.max(rgb, axis=2) <= 20)
        menu = base.copy()
        for color in MENU:
            menu |= np.max(abs(rgb - color), axis=2) <= 3
        chart_pixels = np.max(abs(rgb - BACKGROUND), axis=2) < 12
        if base.mean() > .45 and menu.mean() > .85 and chart_pixels.mean() < .025:
            return None
        return {"error": "unrecognized picture"}

    upright = np.rot90(chart, turn)
    if mirrored:
        upright = upright.swapaxes(0, 1)
    colors = _points(upright, .5 + CORNERS * .14)
    error = int(np.abs(colors - COLORS).max())
    # A horizontal reflection exchanges the two upper marks before the turn.
    result = dict(clockwise=90 * ((turn - mirrored) % 4), mirrored=mirrored, color_error=error)
    # All three stripes must agree. A half-written update or an overlaid
    # graphic is a bad picture, never a new inferred frame number.
    samples = np.stack([_points(upright, np.column_stack((CELLS, np.full(18, y))))
                        for y in (.47, .50, .53)])
    code = tuple(map(int, samples[1, :, 0] > 128))
    frame = sum(b << (8 - i) for i, b in enumerate(code[:9]))
    number = sum(b << (3 - i) for i, b in enumerate(code[9:13]))
    expected = np.where(code, 235, 30)
    if (np.max(abs(samples - expected[None, :, None])) > 45 or number >= len(CLIPS)
            or frame >= CLIPS[number].count or bits(CLIPS[number], frame) != code):
        return dict(result, error="bad frame code")
    result.update(clip=number, frame=frame, aspect=upright.shape[1] / upright.shape[0])
    return result


@dataclass
class Trial:
    clip: Clip
    frames: set = field(default_factory=set)
    turns: set = field(default_factory=set)
    mirrors: int = 0
    color_error: int = 0
    faults: dict = field(default_factory=dict)
    last: int | None = None
    seeking: bool = False
    jumped: bool = False
    after: int = 0
    samples: int = 0
    last_stamp: int | None = None

    def seek(self):
        self.seeking = True

    def accept(self, result, stamp=None):
        """Count repeated frames once. A single bad appearance is enough to fail."""
        self.samples += 1
        if result is None:
            return
        phase = ("seek" if self.seeking or self.jumped and self.after < 3 else
                 "start" if len(self.frames) < 3 else
                 "end" if self.last is not None and self.last >= self.clip.count - self.clip.fps // 2 else
                 "play")

        def fault(reason):
            self.faults.setdefault(reason, (phase, self.samples, result.get("frame")))

        if "clockwise" in result:
            angle = result["clockwise"]
            self.turns.add(angle)
            if angle:
                fault("turned")
            if result["mirrored"]:
                self.mirrors += 1
                fault("mirrored")
            self.color_error = max(self.color_error, result["color_error"])
            if result["color_error"] > 28:
                fault("color")
        if "error" in result:
            return fault(result["error"])
        if result["clip"] != self.clip.number:
            return fault("other clip")
        expected = self.clip.width / self.clip.height
        if self.clip.angle in (90, 270):
            expected = 1 / expected
        if abs(result["aspect"] / expected - 1) > .05:
            fault("wrong aspect")
        index = result["frame"]
        if self.last is None and index > self.clip.fps // 2:
            fault("late first frame")
        if self.last_stamp is not None and stamp is not None:
            # A gap can be a dropped picture. Catch a flash from the future
            # even if the very next update is the requested jump or a menu.
            elapsed = (stamp - self.last_stamp) / 1e9
            if index - self.last > (elapsed + .25) * self.clip.fps:
                fault("unexpected advance")
        if self.last is not None and index < self.last:
            # The one scripted jump is back to the 1 s keyframe. The
            # previous picture may still be up until the seek takes effect.
            if self.seeking:
                if not self.clip.fps <= index <= self.clip.fps + max(2, self.clip.fps // 5):
                    fault("wrong seek target")
                self.jumped, self.seeking = True, False
            else:
                fault("out of order")
        if self.jumped and self.last != index:
            self.after += 1
        self.frames.add(index)
        if index != self.last:
            self.last_stamp = stamp
        self.last = index

    @property
    def ended(self):
        return self.last is not None and self.last >= self.clip.count - self.clip.fps // 2

    @property
    def ok(self):
        return self.ended and self.jumped and self.after >= 3 and not self.faults

    def line(self):
        turns = ",".join(str(n) for n in sorted(self.turns)) or "unknown"
        faults = " ".join(f"{why}@{phase}#{sample}(frame={frame})"
                          for why, (phase, sample, frame) in self.faults.items())
        if self.turns:
            mirrored = "yes" if self.mirrors else "no"
            color = "bad" if self.color_error > 28 else "ok"
        else:
            mirrored = color = "unknown"
        jump = "seen" if self.jumped else "missing"
        end = "seen" if self.ended else "missing"
        return (f"{len(self.frames)}/{self.clip.count} distinct, clockwise={turns} mirror={mirrored} "
                f"color={color} seek={jump} end={end} wrong={faults or ('none' if self.frames else 'unknown')}")
