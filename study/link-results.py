#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check a disposable --https link log. Accept only the specified sequence."""
import re
import sys


def require(ok, message):
    if not ok:
        raise SystemExit(message)


data = sys.stdin.read()
starts = re.findall(r"^LINK commit visit=(\d+)", data, re.M)
require(starts == list(map(str, range(13))) + ["0"], "Missing link or reload commit")
require("LINK redirect visit=10 " in data, "Missing HTTP redirect")
require("LINK click visit=11 loading=1" in data, "No click during loading")
require("tab=0 generation=3 LIVE" in data and "request C tab=0 generation=3" in data,
        "Missing Reload or final Close")
require(" DEAD" not in data and " FULL" not in data and " NLOS" not in data,
        "A tab stopped or a worker was lost")
require("Ten links, a redirect, a click before finish and Reload passed" in data,
        "Missing panel evidence")

live = set()
active = None
pending = {}
killed = set()
retired = []
waiting = None
waits = []
peak = rss = 0
overlap = []
charges = []
for line in data.splitlines():
    if line.startswith("CHARGE ") and "gen=2 " in line:
        row = dict(field.split("=") for field in line.split()[1:])
        peak = max(peak, int(row["peak"]))
        rss = max(rss, int(row["rss"]))
        charges.append((int(row["ms"]), int(row["current"])))
    if not line.startswith("worker ") or "role=web " not in line:
        continue
    row = dict(field.split("=") for field in line.split()[1:])
    event = row["event"]
    when = int(row["launch"]) + int(row["ms"])
    slot = int(row["slot"])
    if event == "initial":
        require(not pending and waiting is None, "Previous page still pending")
        live = {slot}
        active = slot
    elif event == "spawn":
        require(slot not in live and len(live) < 2, "A WEB slot was reused early")
        live.add(slot)
        if len(live) == 2:
            overlap.append([when, 0])
    elif event == "commit":
        require(slot in live and active != slot, "Invalid main worker")
        if active not in live:
            # WebKit may release the old page before the commit packet.
            retired.append(0)
        active = slot
    elif event == "retire":
        require(slot != active and slot in live and slot not in pending, "Unmatched retirement")
        pending[slot] = when
    elif event == "retire-timeout":
        require(slot in pending and slot not in killed and row["code"] == "9",
                "Unexpected WEB retirement signal")
        require(when - pending[slot] >= 2000, "Premature WEB retirement signal")
        killed.add(slot)
    elif event in ("exit", "signal"):
        if slot in pending:
            elapsed = when - pending.pop(slot)
            require(0 <= elapsed <= 2000 or slot in killed, "Missing WEB retirement signal")
            retired.append(elapsed)
            killed.discard(slot)
        if slot in live:
            live.remove(slot)
            if overlap and not overlap[-1][1]:
                overlap[-1][1] = when
    elif event == "wait":
        require(waiting is None, "Unbounded wait queue")
        waiting = when
    elif event == "grant" and waiting is not None:
        waits.append(when - waiting)
        waiting = None
    elif event in ("timeout", "queue-full", "refused"):
        raise SystemExit("A WEB request failed")
require(not pending and len(retired) == 12, "Missing former WEB exit")
require(waiting is None and all(0 <= wait <= 4000 for wait in waits), "Delayed WEB grant")
begin, end = overlap[0]
samples = [size for ms, size in charges if begin <= ms <= end]
require(samples and peak and rss, "No heavy-page overlap sample")
print(f"swaps=12 waits_ms={waits} retirement_ms={min(retired)}..{max(retired)}")
print(f"heavy_overlap_ms={end-begin} sampled_charge={max(samples)} peak={peak} sampled_rss={rss}")
