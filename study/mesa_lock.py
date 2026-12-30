#!/usr/bin/env python3
"""Write study/mesa.lock: what study/mesa.sh needs to build Mesa without LLVM.

Run once under project_step.py, when the Mesa of desktop.lock changes. It takes
Alpine's build recipe at the commit recorded in that mesa package, the source
tarball from Alpine's distfiles mirror and the recipe's patches, each checked
against the recipe's sha512, and the armv7 development packages and Python
modules from the signed Alpine index (alpine.py). image_inputs.py fetches the
listed files into the private store like the other locked inputs.
"""
import hashlib
from pathlib import Path
import re
import shutil
import sys
import tarfile

STUDY = Path(__file__).resolve().parent
sys.path.insert(0, str(STUDY))
import image_inputs
import alpine  # downloads and verifies releases and indexes into TMPDIR

PATCHES = ('23575.patch', 'riscv64-tls.patch')
DEVELOP = ('libdrm-dev libxshmfence-dev libxdamage-dev libxfixes-dev libxrandr-dev libxxf86vm-dev '
           'libxext-dev libx11-dev libxcb-dev xorgproto wayland-dev wayland-protocols expat-dev '
           'zlib-dev zstd-dev').split()
PYTHON = 'py3-mako py3-markupsafe py3-yaml py3-packaging'.split()
APORTS = 'https://gitlab.alpinelinux.org/alpine/aports/-/raw/'
DISTFILES = 'https://distfiles.alpinelinux.org/distfiles/v3.25/'

rows = []
store = image_inputs.store()


def add(kind, name, version, file, path):
    rows.append('\t'.join((kind, name, version, str(file.stat().st_size),
                           image_inputs.sha(file), path)))
    local, _ = image_inputs.place(kind, name, version, path)
    (store / local).parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    shutil.copyfile(file, store / local)


[mesa] = [line.split('\t') for line in (STUDY / 'desktop.lock').read_text().splitlines()
          if line.startswith('main\tmesa\t')]
version = mesa[2]
package = store / f'alpine/main/armv7/mesa-{version}.apk'
with tarfile.open(package, 'r:gz', ignore_zeros=True) as apk:
    info = apk.extractfile('.PKGINFO').read().decode()
[commit] = re.findall(r'^commit = ([0-9a-f]{40})$', info, re.M)
recipe = alpine.A / 'APKBUILD'
alpine.curl(f'{APORTS}{commit}/main/mesa/APKBUILD', recipe)
sums = dict(reversed(line.split()) for line in
            re.search(r'sha512sums="\n(.*?)\n"', recipe.read_text(), re.S)[1].splitlines())
tarball = f'mesa-{version.rsplit("-", 1)[0]}.tar.xz'
for name, url in [(tarball, DISTFILES + tarball),
                  *((p, f'{APORTS}{commit}/main/mesa/{p}') for p in PATCHES)]:
    file = alpine.A / name
    alpine.curl(url, file)
    assert hashlib.sha512(file.read_bytes()).hexdigest() == sums[name], name
    add('source', name, version, file, url)

wanted = {}
text = alpine.apk('add', '--simulate', *DEVELOP, *PYTHON)
installed = set(re.findall(r'^P:(.+)$', (alpine.A / 'armv7/lib/apk/db/installed').read_text(), re.M))
for name, number in re.findall(r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)', text):
    # The interpreter and its libraries come from the host.
    if name not in installed and (name in PYTHON or not name.startswith(('py3-', 'python3'))):
        wanted[name] = number
for name, number in sorted(wanted.items()):
    repo, size, _ = alpine.entries[name, number]
    path = f'{repo}/armv7/{name}-{number}.apk'
    file = alpine.A / path
    file.parent.mkdir(parents=True, exist_ok=True)
    alpine.curl(f'{alpine.base}/{path}', file)
    alpine.apk('verify', str(file))
    assert file.stat().st_size == size
    add('mesa', name, number, file, path)

(STUDY / 'mesa.lock').write_text(image_inputs.HEADER + '\n' + '\n'.join(sorted(rows)) + '\n')
print(f'mesa.lock rows={len(rows)} recipe={commit}')
