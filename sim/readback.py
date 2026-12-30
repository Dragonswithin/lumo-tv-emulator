# SPDX-License-Identifier: GPL-2.0-or-later
"""Opt-in M60-D1 estimate of the uncached loads of each H.264 picture.

The host counts the bytes taken by actual ARM instructions. The estimate
uses decimal MB/s, perfect overlap between cores and the measured aggregate
limits. It does not add the ordinary uncached wait a second time.
"""
import os
import struct

PAGE = 0xa1000
MAGIC = 0x52425031
HEADER = struct.Struct("<5I")
FRAME = struct.Struct("<8I20Q")
SIZE = FRAME.size * 1024
CLASSES = ("scalar", "ldm32", "neon32", "neon64", "other")
LIMIT = 33.3


def prepare(video):
    os.pwrite(video, struct.pack("<I", MAGIC), PAGE)


def estimate(cores):
    """Bound the cost of the observed bytes under the benchmark assumptions."""
    active = sum(any(core) for core in cores)
    totals = [sum(values) for values in zip(*cores)]

    def ms(other, three):
        # Unmeasured multiple-register lengths bracketed by the word and
        # fast burst prices. Four cores get no assumed speedup over three.
        speeds = (20.7, 145, 145, 141, other)
        longest = max(sum(n / rate for n, rate in zip(core, speeds)) for core in cores)
        bus = sum(totals) / (145 if active < 2 else 285 if active == 2 else three)
        return max(longest, bus) / 1000

    low, high = ms(145, 420), ms(20.7, 401)
    result = ("no reads" if not active else "MISSED" if low > LIMIT else
              "uncertain" if high > LIMIT else "within")
    return dict(bytes=totals, active=active, low_ms=low, high_ms=high, result=result)


def read(video):
    if os.pread(video, 4, PAGE) != struct.pack("<I", MAGIC):
        return None
    raw = os.pread(video, SIZE, PAGE)
    _, serial, _, overwritten, dropped = HEADER.unpack_from(raw)
    pictures = []
    for at in range(FRAME.size, SIZE, FRAME.size):
        number, live, stream, address, length, store, pitch, rows, *counts = FRAME.unpack_from(raw, at)
        # The decoder invalidates the serial while reusing a slot. The high
        # half of each counter identifies its frame even during publication.
        if not number or number > serial or any(c >> 32 != number for c in counts):
            continue
        values = [c & 0xffffffff for c in counts]
        if not any(values):
            continue
        cores = [values[i:i + 5] for i in range(0, 20, 5)]
        pictures.append(dict(number=number, stream=stream, store=store, address=address,
                             length=length, pitch=pitch, rows=rows, live=bool(live), cores=cores,
                             saturated=0xffffffff in values, **estimate(cores)))
    pictures.sort(key=lambda picture: picture["number"])
    return dict(decoded=serial, overwritten=overwritten, dropped=dropped, pictures=pictures)


def describe(data):
    if data is None:
        return []
    pictures = data["pictures"]
    misses = sum(p["result"] == "MISSED" for p in pictures)
    lines = [f"H.264 uncached reads · {data['decoded']} decoded · {len(pictures)} with reads in history · "
             f"{misses} over {LIMIT} ms · {data['overwritten']} overwritten · {data['dropped']} dropped"]
    for p in pictures:
        detail = " ".join(f"{label}={n}" for label, n in zip(CLASSES, p["bytes"]) if n)
        duration = f"{p['low_ms']:.2f}"
        if p["low_ms"] != p["high_ms"]:
            duration += f"–{p['high_ms']:.2f}"
        state = " · live" if p["live"] else ""
        if p["saturated"]:
            state += " · saturated"
        lines.append(f"#{p['number']} stream {p['stream']} · {p['active']} cores · {detail} bytes · "
                     f"estimated {duration} ms · {p['result']} {LIMIT} ms{state}")
    return lines
