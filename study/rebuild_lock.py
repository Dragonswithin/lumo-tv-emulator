#!/usr/bin/env python3
"""Write study/NAME.lock: what study/NAME.sh needs to rebuild a program.

`rebuild_lock.py corepad` or `rebuild_lock.py libfm-qt`, once under
project_step.py, when that package of desktop.lock changes. It takes Alpine's
build recipe at the commit recorded in the package, the source tarball from
Alpine's distfiles mirror, checked against the recipe's sha512, and the
development packages from the signed Alpine index (alpine.py), each in the
version of the library that the image runs. image_inputs.py fetches the listed
files into the private store like the other locked inputs. X11 headers come
from mesa.lock.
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


def locked(name):
    """Version of one package of desktop.lock."""
    [version] = [f[2] for f in (line.split('\t') for line in
                 (STUDY / 'desktop.lock').read_text().splitlines()) if f[1] == name]
    return version


# The source's ending, and the development packages with the package of
# desktop.lock that each has to match.
PROGRAMS = {
    'corepad': ('tar.gz', {'libcprime-dev': 'libcprime'}),
    'libfm-qt': ('tar.xz', {'glib-dev': 'glib', 'libexif-dev': 'libexif',
                            'menu-cache-dev': 'menu-cache',
                            'qt6-qtbase-private-dev': 'qt6-qtbase', 'gettext-dev': 'libintl'}),
}
[program] = sys.argv[1:]
ending, develop = PROGRAMS[program]
version = locked(program)
package = store / f'alpine/community/armv7/{program}-{version}.apk'
with tarfile.open(package, 'r:gz', ignore_zeros=True) as apk:
    info = apk.extractfile('.PKGINFO').read().decode()
[commit] = re.findall(r'^commit = ([0-9a-f]{40})$', info, re.M)
recipe = alpine.A / 'APKBUILD'
alpine.curl(f'{APORTS}{commit}/community/{program}/APKBUILD', recipe)
tarball = f'{program}-{version.rsplit("-", 1)[0]}.{ending}'
[digest] = re.findall(rf'^([0-9a-f]{{128}})  {re.escape(tarball)}$', recipe.read_text(), re.M)
file = alpine.A / tarball
alpine.curl(DISTFILES + tarball, file)
assert hashlib.sha512(file.read_bytes()).hexdigest() == digest, tarball
add('source', tarball, version, file, DISTFILES + tarball)

for name, base in develop.items():
    number = locked(base)
    repo, size, _ = alpine.entries[name, number]
    path = f'{repo}/armv7/{name}-{number}.apk'
    file = alpine.A / path
    file.parent.mkdir(parents=True, exist_ok=True)
    alpine.curl(f'{alpine.base}/{path}', file)
    alpine.apk('verify', str(file))
    assert file.stat().st_size == size
    add('rebuild', name, number, file, path)

(STUDY / f'{program}.lock').write_text(image_inputs.HEADER + '\n' + '\n'.join(sorted(rows)) + '\n')
print(f'{program}.lock rows={len(rows)} recipe={commit}')
