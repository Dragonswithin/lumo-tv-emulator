#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Print hardware/lumo-bursts.h, the compressed test tone for the HDMI inputs.

FFmpeg encodes 400 Hz on the left and 600 Hz on the right at 48 kHz, 18 dB
below full scale like the PCM tone. Five frames hold whole periods of both,
so frames from the middle of a long encoding can repeat without a seam.
Needed only to change the tone:

    python3 tools/make-bursts.py > hardware/lumo-bursts.h

A device that turns E-AC-3 into AC-3 for an optical output takes the SNR
offset of the AC-3 frame from the stream (ETSI TS 102 366, Annex E,
convsnroffste). The TV's firmware is one. It gives up on every frame without
that field, and FFmpeg never writes it. with_offset() puts it in and
repairs the checksum. Everything behind it moves into the frame's padding.
"""

import subprocess

TONE = "aevalsrc=0.125*sin(2*PI*400*t)|0.125*sin(2*PI*600*t):s=48000:d=1"
SKIP, FRAMES, SIZE = 20, 5, 384  # 96 kbit/s in frames of 1536 samples
# Without these two tools the fields up to the offset are few and fixed.
OPTIONS = {"ac3": (), "eac3": ("-channel_coupling", "0", "-stereo_rematrixing", "0")}


def crc(data):
    """The CRC-16 of an AC-3 frame."""
    value = 0
    for byte in data:
        value ^= byte << 8
        for _ in range(8):
            value = (value << 1 ^ 0x8005) & 0xFFFF if value & 0x8000 else value << 1
    return value


def offset_place(bits):
    """Read a frame's fields in order. Return where convsnroffste is in its first block, and the frame's own SNR offset."""
    at = 0

    def take(count=1):
        nonlocal at
        at += count
        return int(bits[at - count:at], 2)

    def need(condition, what):
        if not condition:
            raise SystemExit(f"Unexpected {what} from the eac3 encoder")

    header = [take(n) for n in (16, 2, 3, 11, 2, 2, 3, 1, 5)]
    need(header == [0x0B77, 0, 0, SIZE // 2 - 1, 0, 3, 2, 0, 16], "frame header")
    take(5)  # dialogue level
    if take():
        take(8)
    need(not take(), "mixing data")
    if take():  # information about the program
        take(9)
        if take():
            take(8)
        take()
    if take():
        take(8 * (take(6) + 1))
    each_block = take()
    need(not take(), "transform")
    need(not take(10), "optional tool")  # SNR offset per frame, no transient, dither, bit allocation or skip fields
    need(not take(), "coupling")
    for _ in range(5):
        need(not take() or not take(), "coupling")
    if each_block:
        strategies = take(2), take(2)
        take(20)
    else:
        strategies = tuple(1 if code < 4 else 2 if code < 16 else 3 for code in (take(5), take(5)))
    take(10)  # exponents for the converter
    own = take(10)
    need(not take(), "place of blocks")
    need(not take(2), "dynamic range or spectral extension")
    take(4)  # rematrixing of four bands
    ends = [37 + 3 * (take(6) + 12) for _ in range(2)]
    for strategy, end in zip(strategies, ends):
        groups = {1: (end - 1) // 3, 2: (end + 2) // 6, 3: (end + 8) // 12}[strategy]
        take(4 + 7 * groups + 2)
    return at, own


def with_offset(frame):
    """Give a frame the converter's SNR offset. Its own serves: the AC-3 frame has far more room for the same samples."""
    bits = "".join(f"{byte:08b}" for byte in frame[:-2])
    at, own = offset_place(bits)
    if crc(frame[2:]) or bits[at] != "0" or "1" in bits[-13:-1]:
        raise SystemExit("The eac3 frame has another checksum, an offset already, or no room for one")
    bits = bits[:at] + f"1{own:010b}" + bits[at + 1:-11] + bits[-1]
    data = int(bits, 2).to_bytes(SIZE - 2, "big")
    return data + crc(data[2:]).to_bytes(2, "big")


def frames(codec):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", TONE, "-c:a", codec, "-b:a", "96k",
                          *OPTIONS[codec], "-f", codec, "-"], stdout=subprocess.PIPE, check=True).stdout
    raw = raw[SKIP * SIZE:][:FRAMES * SIZE]
    cut = [raw[i:i + SIZE] for i in range(0, len(raw), SIZE)]
    if len(raw) != FRAMES * SIZE or any(frame[:2] != b"\x0b\x77" for frame in cut):
        raise SystemExit(f"Unexpected frame size from the {codec} encoder")
    return b"".join(with_offset(frame) for frame in cut) if codec == "eac3" else raw


def main():
    print("""/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Five frames each of AC-3 and E-AC-3 that repeat without a seam: the test
 * tone of hardware/lumo-coded.h, 400 Hz on the left and 600 Hz on the right.
 * Made by tools/make-bursts.py with FFmpeg's encoders. Do not edit. */
#ifndef LUMO_BURSTS_H
#define LUMO_BURSTS_H

#include <stdint.h>
""")
    print(f"#define COD_FRAMES {FRAMES}u\n#define COD_BYTES  {SIZE}u /* in one frame */")
    for codec in OPTIONS:
        raw = frames(codec)
        print(f"\nstatic const uint8_t cod_{codec}[COD_FRAMES * COD_BYTES] = {{")
        for i in range(0, len(raw), 24):
            print("    " + ", ".join(str(byte) for byte in raw[i:i + 24]) + ",")
        print("};")
    print("\n#endif")


if __name__ == "__main__":
    main()
