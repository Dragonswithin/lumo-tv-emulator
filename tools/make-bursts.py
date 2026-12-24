#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Print hardware/lumo-bursts.h, the compressed test tone for the HDMI inputs.

FFmpeg encodes 400 Hz on the left and 600 Hz on the right at 48 kHz, 18 dB
below full scale like the PCM tone. Five frames hold whole periods of both,
so frames from the middle of a long encoding can repeat without a seam.
Needed only to change the tone:

    python3 tools/make-bursts.py > hardware/lumo-bursts.h
"""

import subprocess

TONE = "aevalsrc=0.125*sin(2*PI*400*t)|0.125*sin(2*PI*600*t):s=48000:d=1"
SKIP, FRAMES, SIZE = 20, 5, 384  # 96 kbit/s in frames of 1536 samples

print("""/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Five frames each of AC-3 and E-AC-3 that repeat without a seam: the test
 * tone of hardware/lumo-coded.h, 400 Hz on the left and 600 Hz on the right.
 * Made by tools/make-bursts.py with FFmpeg's encoders. Do not edit. */
#ifndef LUMO_BURSTS_H
#define LUMO_BURSTS_H

#include <stdint.h>
""")
print(f"#define COD_FRAMES {FRAMES}u\n#define COD_BYTES  {SIZE}u /* in one frame */")
for codec in ("ac3", "eac3"):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", TONE, "-c:a", codec, "-b:a", "96k",
                          "-f", codec, "-"], stdout=subprocess.PIPE, check=True).stdout[SKIP * SIZE:][:FRAMES * SIZE]
    if len(raw) != FRAMES * SIZE or any(raw[i:i + 2] != b"\x0b\x77" for i in range(0, len(raw), SIZE)):
        raise SystemExit(f"Unexpected frame size from the {codec} encoder")
    print(f"\nstatic const uint8_t cod_{codec}[COD_FRAMES * COD_BYTES] = {{")
    for i in range(0, len(raw), 24):
        print("    " + ", ".join(str(byte) for byte in raw[i:i + 24]) + ",")
    print("};")
print("\n#endif")
