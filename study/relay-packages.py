#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble the guest firewall tool only in the verified Alpine scratch."""
import re
import subprocess

import alpine as a

root = a.T / 'relay-tools'
if root.exists():
    raise SystemExit("Use an empty private relay-tools directory")
# The shared xt_owner extension ships with the frontend package.
seeds = ['iptables-legacy', 'iptables']
packages = a.apk('add', '--simulate', *seeds)
files = []
for name, revision in re.findall(r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)', packages):
    repo, size, _ = a.entries[name, revision]
    key = f'{repo}/armv7/{name}-{revision}.apk'
    path = a.A / key
    a.curl(f'{a.base}/{key}', path)
    if path.stat().st_size != size:
        raise SystemExit("Wrong package size")
    files.append(str(path))
if not files:
    raise SystemExit("Missing legacy firewall tools")
a.apk('verify', *files)
subprocess.run(['cp', '-a', '--reflink=auto', a.A / 'armv7', root], check=True)
print(a.apk('add', '--no-scripts', '--usermode', *seeds, root=root))
