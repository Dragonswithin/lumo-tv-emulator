#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Make four-second phone movies for the headless panel check.

    python3 -B tools/sideways_clips.py DIRECTORY [CLIP ...]

Each name describes the stored dimensions, rate and counter-clockwise
display rotation in degrees. FFmpeg with libx264 and AAC is required.
"""

import argparse
from dataclasses import dataclass
from pathlib import Path
import subprocess

SECONDS = 4
COLORS = ((220, 60, 55), (45, 185, 90), (50, 100, 225), (240, 200, 50))
# Keep the fill clear of all six USB cover colors, including after YUV conversion.
BACKGROUND = (76, 56, 160)
LIGHT, DARK = (235,) * 3, (30,) * 3


@dataclass(frozen=True)
class Clip:
    number: int
    width: int
    height: int
    fps: int
    angle: int

    @property
    def count(self):
        return self.fps * SECONDS

    @property
    def name(self):
        if not self.number:
            return "upright"
        rotation = f"-r{self.angle}" if self.angle else ""
        return f"{self.width}x{self.height}-{self.fps}{rotation}"


CLIPS = (Clip(0, 960, 544, 15, 0),
         *(Clip(1 + 3 * i + j, width, 1088, fps, angle)
           for i, (width, fps) in enumerate(((1440, 15), (1920, 30), (1920, 58)))
           for j, angle in enumerate((90, 180, 270))),
         Clip(10, 720, 1280, 30, 0), Clip(11, 2224, 1088, 15, 0))


def bits(clip, frame):
    """Nine bits of frame number, four of clip number, five check bits. Most significant first."""
    # Shortened Hamming code. Each data bit toggles a different combination
    # of at least two checks. The offset leaves a visible mark even on frame 0.
    data = frame << 4 | clip.number
    check = 0b10101
    for i, mask in enumerate((3, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 17, 18)):
        if data & (1 << i):
            check ^= mask
    return tuple(int(bit) for bit in f"{data:013b}{check:05b}")


def frames(clip):
    """Yield upright 400 × 400 RGB charts, reusing one buffer. The encoder scales them to fit."""
    pixels = bytearray(BACKGROUND) * (400 * 400)

    def box(x, y, w, h, color):
        row = bytes(color) * w
        for line in range(y, y + h):
            start = (400 * line + x) * 3
            pixels[start:start + len(row)] = row

    # Clockwise from the upper left. Independent gray squares tell an
    # incorrect turn or mirror from an error in the color conversion.
    for i, (dx, dy) in enumerate(((-1, -1), (1, -1), (1, 1), (-1, 1))):
        box(172 + 150 * dx, 172 + 150 * dy, 56, 56, COLORS[i])
        box(182 + 90 * dx, 182 + 90 * dy, 36, 36, ((235, 170, 100, 30)[i],) * 3)
        # Repeat each color inside the area left clear by the transport bar
        # even when the movie is on its side. Keep the whole code there too.
        box(188 + 56 * dx, 188 + 56 * dy, 24, 24, COLORS[i])
        for n in range(i + 1):
            box(200 + 150 * dx - 6 * i + 12 * n - 3, 200 + 100 * dy - 12, 6, 24, LIGHT)

    # An up arrow above the code and decimal digits below it.
    for y in range(40):
        box(200 - y, 25 + y, 2 * y + 1, 1, LIGHT)
    box(187, 65, 27, 66, LIGHT)
    segments = ((4, 0, 24, 6), (26, 5, 6, 25), (26, 34, 6, 25), (4, 58, 24, 6),
                (0, 34, 6, 25), (0, 5, 6, 25), (4, 29, 24, 6))
    digits = ("abcdef", "bc", "abdeg", "abcdg", "bcfg", "acdfg", "acdefg", "abc", "abcdefg", "abcdfg")
    for frame in range(clip.count):
        for i, bit in enumerate(bits(clip, frame)):
            box(110 + i * 10, 176, 10, 48, LIGHT if bit else DARK)
        for i, digit in enumerate(f"{frame:03d}"):
            for key, (x, y, w, h) in zip("abcdefg", segments):
                box(142 + i * 42 + x, 268 + y, w, h, LIGHT if key in digits[int(digit)] else BACKGROUND)
        yield pixels


def generate(clip, path):
    """Encode the inverse turn into the samples and put the correction in the MP4 track matrix."""
    turn = {0: "", 90: "transpose=clock,", 180: "hflip,vflip,", 270: "transpose=cclock,"}[clip.angle]
    matrix = ["-display_rotation", str(clip.angle)] if clip.angle else []
    space = "bt709" if clip.height > 576 else "smpte170m"
    video = f"{turn}scale={clip.width}:{clip.height}:flags=neighbor:out_color_matrix={space},setsar=1"
    # 80 ms of 1 kHz at each integer second, including the first picture.
    audio = f"aevalsrc='0.125*sin(2*PI*1000*t)*lt(mod(n,48000),3840)':s=48000:d={SECONDS}"
    command = ["ffmpeg", "-v", "error", "-nostdin", "-n", "-filter_threads", "2",
               "-f", "rawvideo", "-pixel_format", "rgb24", "-video_size", "400x400",
               "-framerate", str(clip.fps), "-noautorotate", *matrix, "-i", "pipe:0",
               "-f", "lavfi", "-i", audio, "-vf", video, "-colorspace", space, "-pix_fmt", "yuv420p",
               "-c:v", "libx264", "-threads:v", "3", "-preset", "veryfast", "-crf", "17",
               "-refs", "1", "-bf", "0", "-g", str(clip.fps), "-sc_threshold", "0",
               "-c:a", "aac", "-ac", "2", "-b:a", "96k", "-movflags", "+faststart", str(path)]
    with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
        try:
            with encoder.stdin:
                for pixels in frames(clip):
                    encoder.stdin.write(pixels)
        except BrokenPipeError:
            pass  # use the encoder's exit status below
    if encoder.returncode:
        raise subprocess.CalledProcessError(encoder.returncode, command)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("clips", nargs="*", help="names without .mp4, default all")
    args = parser.parse_args()
    by_name = {clip.name: clip for clip in CLIPS}
    for name in args.clips:
        if name not in by_name:
            parser.error(f"Unknown clip {name!r}. Choose from {', '.join(by_name)}")
    args.directory.mkdir(parents=True, exist_ok=True)
    for name in args.clips or by_name:
        path = args.directory / f"{name}.mp4"
        generate(by_name[name], path)
        print(path, flush=True)


if __name__ == "__main__":
    main()
