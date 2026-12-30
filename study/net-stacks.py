#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read a private net-hop-stage --net-stacks transcript on stdin.

Use only local images. Install matching signed distribution debug files
in $TMPDIR/symbols/usr/lib/debug/.build-id before the second pass.
No remote symbol lookup. Only possible return PCs are reported.
"""
from collections import defaultdict
from functools import lru_cache
import os
from pathlib import Path
import re
import subprocess
import sys

root = Path(os.environ['TMPDIR']).resolve()
if root.parent != Path('/var/tmp') or not root.name.startswith('project-step.'):
    raise SystemExit('Private guest scratch required')
image = root / 'web-data/lumo-extras/web/foreground/usr/lib'
symbols = root / 'symbols/usr/lib/debug/.build-id'
os.environ['DEBUGINFOD_URLS'] = ''
os.environ['LC_ALL'] = 'C'


def tool(*args):
    return subprocess.check_output(args, text=True, errors='replace', timeout=20).strip()


def identity(path):
    ident = re.search(r'Build ID: ([0-9a-f]{40,64})', tool('readelf', '-n', path))
    return ident[1] if ident else None


@lru_cache(None)
def module(name):
    if name == 'worker':
        path = root / 'wpe-build/net-worker'
    else:
        paths = {p.resolve() for p in image.rglob(name)
                 if p.is_file() and p.resolve().is_relative_to(image)}
        if len(paths) != 1:
            return None
        path, = paths
    ident = identity(path)
    debug = symbols / ident[:2] / (ident[2:] + '.debug') if ident else None
    if debug and debug.is_file():
        if not debug.resolve().is_relative_to(symbols) or identity(debug) != ident:
            raise ValueError('Wrong debug identity')
    else:
        debug = None
    print(f"image={name} id={ident} symbols={'debug' if debug else 'dynamic only'}")
    segments = []
    for line in tool('readelf', '-Wl', path).splitlines():
        cols = line.split()
        if cols and cols[0] == 'LOAD' and 'E' in ''.join(cols[6:-1]):
            off, vaddr, size = (int(cols[i], 16) for i in (1, 2, 4))
            segments.append((off, off + size, vaddr - off))
    return debug or path, segments


def locate(pc, maps):
    address = pc & ~1  # Thumb state
    for lo, hi, off, name in maps:
        if not lo <= address < hi:
            continue
        mod = module(name)
        if not mod:
            return None
        obj, segments = mod
        fpos = address - lo + off
        for start, end, adjust in segments:
            if start <= fpos < end:
                return obj, name, fpos + adjust
    return None


def describe(records):
    maps, stops, words, totals = set(), {}, defaultdict(list), {}
    for row in records:
        parts = row.split()
        if parts[0] == 'KMAP':
            if not re.fullmatch(r'[A-Za-z0-9_+.-]{1,95}', parts[5]):
                raise ValueError('Unexpected module name')
            maps.add((*[int(n, 16) for n in parts[2:5]], parts[5]))
            continue
        if parts[3:5] != ['role=2', 'mark=1']:
            continue
        kind = int(parts[5][5:])
        tid, *data = [int(n) for n in parts[6:]]
        if kind == 6:
            nr, loc, op, sp, pc, top, err = data
            stops[tid] = (nr, loc & 0xffffffff, op, sp & 0xffffffff, pc & 0xffffffff, err)
        if kind == 7:
            for i in range(data[0]):
                words[tid].append((data[2*i+1], data[2*i+2] & 0xffffffff))
        if kind == 8:
            totals[tid] = data[0]

    frames, targets = defaultdict(list), defaultdict(dict)
    for tid, (_, _, _, _, pc, _) in stops.items():
        for offset, word in [(-1, pc), *words[tid]]:
            match = locate(word, maps)
            if not match:
                continue
            obj, name, vaddr = match
            # Return addresses point after the call. The PC is the actual PC.
            target = vaddr if offset == -1 else vaddr - (2 if word & 1 else 4)
            if target < 0:
                continue
            targets[obj][target] = ''
            frames[tid].append((offset, name, obj, target))
    for obj, addrs in targets.items():
        lines = tool('llvm-addr2line', '-C', '-f', '-e', obj, *(hex(a) for a in addrs)).splitlines()
        if len(lines) != 2 * len(addrs):
            raise ValueError('Incomplete symbol output')
        for index, addr in enumerate(addrs):
            addrs[addr] = ' '.join(lines[2*index:2*index+2])
    for tid in sorted(set(totals) | set(stops)):
        count = totals.get(tid, -1)
        if count < 0 or count != len(words[tid]) or tid not in stops:
            print(f'tid={tid} unavailable_or_incomplete={count}')
            continue
        nr, loc, op, sp, pc, err = stops[tid]
        block = f' futex={loc:#x} op={op}' if nr == 240 else ''
        print(f'tid={tid} syscall={nr}{block} sp={sp:#x} pc={pc:#x} candidates={count}')
        for offset, name, obj, addr in frames[tid]:
            label = 'pc' if offset == -1 else f'sp+{offset}'
            print(f'  {label} {name}+{addr:#x} {targets[obj][addr]}')
    if not totals:
        raise ValueError('Missing NET stack sample')


def main(lines):
    samples = defaultdict(list)
    for line in lines:
        match = re.match(r'^(?:KMAP|HOP) launch=(\d+) ', line)
        if match:
            samples[match[1]].append(line)
    if not samples:
        raise ValueError('No samples')
    for launch, rows in samples.items():
        print(f'launch={launch}')
        describe(rows)


if __name__ == '__main__':
    main(sys.stdin)
