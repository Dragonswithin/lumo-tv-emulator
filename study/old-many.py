#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Give the pinned control just the same synthetic DNS answers and delays."""
from pathlib import Path
import os
import sys

root = Path(os.environ['TMPDIR']).resolve(strict=True)
relative = Path('bridge/examples/browse/adapter.rs')
target = Path(sys.argv[1]).resolve(strict=True)
if (root.parent != Path('/var/tmp') or not root.name.startswith('project-step.')
        or root.stat().st_uid != os.getuid() or target != root / 'links' / relative
        or target.stat().st_nlink != 1):
    raise SystemExit("expected a private staged adapter")

def resolver(source):
    start = source.index('struct Names;')
    return source[start:source.index('pub(super) fn start(', start)]

old = target.read_text()
new = (Path(__file__).resolve().parents[1] / relative).read_text()
target.write_text(old.replace(resolver(old), resolver(new), 1))
