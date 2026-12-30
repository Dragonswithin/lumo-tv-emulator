#!/usr/bin/env python3
"""Lock and fetch the inputs of the desktop image (study/desktop-image.sh).

`lock LUMO_TV` writes study/build.lock once: it verifies the signed Alpine
releases and indexes (through alpine.py) and Debian's signed InRelease,
resolves the build tools and records every file with its size and sha256.
`fetch` fills a private store with every file of the lock files.
A file already in the store is used first, because mirrors drop old versions.
Nothing is used before its checksum matches. `link` lays the store out the way
extra.py, wpe-build.sh and desktop-image.sh expect it under TMPDIR.

The store is $LUMO_DESKTOP_INPUTS, by default
~/.local/share/lumo-tv/desktop-inputs (mode 0700), outside Git and /var/tmp.
`lock` runs inside a project step; only it reads live package indexes.
"""
import hashlib
import lzma
import os
from pathlib import Path
import re
import subprocess
import sys

STUDY = Path(__file__).resolve().parent
LOCK = STUDY / 'build.lock'
HEADER = 'kind\tname\tversion\tbytes\tsha256\tpath'
ALPINE = 'https://dl-cdn.alpinelinux.org/alpine/v3.25/'
DEBIAN = 'https://deb.debian.org/debian/'
KEY_URL = 'https://alpinelinux.org/keys/ncopa.asc'
# Headers and link files only; the runtime libraries come from desktop.lock.
TARGET = ('musl-dev libgcc wayland-dev libxkbcommon-dev qt6-qtbase-dev g++ '
          'libstdc++ libstdc++-dev wayland-protocols').split()
# Parts of Alpine's rustc closure that only a native C compiler would need.
SKIP = {'gcc', 'binutils', 'gmp', 'isl26', 'jansson', 'libgcc-static', 'libgomp', 'mpc1', 'mpfr4'}


def store():
    path = Path(os.environ.get('LUMO_DESKTOP_INPUTS')
                or Path.home() / '.local/share/lumo-tv/desktop-inputs')
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    return path


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def place(kind, name, version, path):
    """Store-relative path of one row and the address it came from."""
    if kind == 'key':
        return Path('alpine/ncopa.asc'), KEY_URL
    if kind == 'alpine' and path.startswith('releases/'):
        # extra.py looks for a release signature next to the release itself.
        return Path('alpine') / Path(path).name, ALPINE + path
    # 'mesa' rows are mesa.lock's, 'rebuild' rows those of the rebuilt programs
    # (rebuild_lock.py); both lock their sources as 'source'.
    if kind in ('alpine', 'mesa', 'rebuild'):
        return Path('alpine') / path, ALPINE + path
    if kind == 'source':
        return Path('source') / Path(path).name, path
    # 'guest' rows serve only image-guest.sh and never enter the image.
    if kind in ('deb', 'view', 'guest'):
        return Path(kind) / Path(path).name, DEBIAN + path
    raise SystemExit('Unknown kind ' + kind)


def rows():
    """Every locked file as (store path, url, size or None, sha256)."""
    out = []
    lines = []
    for lock_file in (LOCK, STUDY / 'mesa.lock', STUDY / 'corepad.lock', STUDY / 'libfm-qt.lock'):
        if lock_file.exists():
            head, *rest = lock_file.read_text().splitlines()
            assert head == HEADER, f'Unknown {lock_file.name} format'
            lines += rest
    for line in lines:
        kind, name, version, size, digest, path = line.split('\t')
        out.append((*place(kind, name, version, path), int(size), digest))
    for line in (STUDY / 'desktop.lock').read_text().splitlines()[1:]:
        source, name, version, size, digest = line.split('\t')
        path = (f'releases/{name}/alpine-minirootfs-{version}-{name}.tar.gz'
                if source == 'release' else f'{source}/armv7/{name}-{version}.apk')
        local = Path(path).name if source == 'release' else path
        out.append((Path('alpine') / local, ALPINE + path, int(size), digest))
    return out


def get(target, url):
    target.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    part = target.with_name(target.name + '.part')
    subprocess.run(['curl', '-qfsS', '--proto', '=https', '--max-time', '300', '--retry', '2',
                    '-o', part, url], check=True)
    return part


def fetch():
    root, missing, fetched, total = store(), [], 0, 0
    for local, url, size, digest in rows():
        target = root / local
        if not (target.is_file() and sha(target) == digest):
            try:
                part = get(target, url)
            except subprocess.CalledProcessError:
                missing.append(url)
                continue
            if part.stat().st_size != size or sha(part) != digest:
                raise SystemExit(f'Checksum mismatch for {url}')
            part.replace(target)
            fetched += 1
        total += size
    if missing:
        raise SystemExit('Not on the mirror and not in the store:\n' + '\n'.join(missing))
    print(f'inputs verified={len(rows())} fetched={fetched} bytes={total}')


def link(tmp):
    """Copy the verified store into scratch; nothing there writes back."""
    root = store()
    fetch()
    for local, *_ in rows():
        folder = {'alpine': tmp / 'alpine', 'deb': tmp / 'deb',
                  'view': tmp / 'view-deps/downloads', 'guest': tmp / 'deb',
                  'source': tmp / 'source'}[local.parts[0]]
        target = folder.joinpath(*local.parts[1:])
        target.parent.mkdir(parents=True, exist_ok=True)
        if not target.exists():
            subprocess.run(['cp', '--reflink=auto', root / local, target], check=True)


def lock(tv):
    """Resolve the build tools once from signed indexes and write build.lock."""
    sys.path.insert(0, str(STUDY))
    import alpine  # downloads and verifies releases and indexes into TMPDIR
    out, seen = [], set()

    def add(kind, name, version, path, file):
        if path not in seen:
            seen.add(path)
            out.append('\t'.join((kind, name, version, str(file.stat().st_size), sha(file), path)))

    add('key', 'ncopa', '-', 'ncopa.asc', alpine.A / 'ncopa.asc')
    for arch in ('armv7', 'x86_64'):
        name = f'alpine-minirootfs-{alpine.version}-{arch}.tar.gz.asc'
        # The signature lies next to the release, stored beside it by name.
        add('alpine', 'minirootfs-' + arch, alpine.version, f'releases/{arch}/{name}', alpine.A / name)

    def apk_row(repo, arch, name, version):
        path = f'{repo}/{arch}/{name}-{version}.apk'
        file = alpine.A / path
        file.parent.mkdir(parents=True, exist_ok=True)
        alpine.curl(f'{alpine.base}/{path}', file)
        (host if arch == 'x86_64' else alpine.apk)('verify', str(file))
        add('alpine', name, version, path, file)

    for name in TARGET:
        [(version, entry)] = [(v, e) for (n, v), e in alpine.entries.items() if n == name]
        apk_row(entry[0], 'armv7', name, version)

    host_root = alpine.A / 'x86_64'

    def host(*args):
        return subprocess.check_output(
            [host_root / 'lib/ld-musl-x86_64.so.1', '--library-path',
             f'{host_root}/lib:{host_root}/usr/lib', host_root / 'sbin/apk', '--root', host_root,
             '--arch', 'x86_64', '--repositories-file', alpine.A / 'repos', '--no-network', *args],
            text=True)

    for repo in ('main', 'community'):
        index = alpine.A / repo / 'x86_64/APKINDEX.tar.gz'
        index.parent.mkdir(parents=True, exist_ok=True)
        alpine.curl(f'{alpine.base}/{repo}/x86_64/APKINDEX.tar.gz', index)
    host('update')
    pattern = r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)'
    for name, version in re.findall(pattern, host('add', '--simulate', 'rust')):
        if name not in SKIP:
            apk_row('main', 'x86_64', name, version)
    [rust] = re.findall(r'\) Installing rust \(([^)]+)\)', alpine.apk('add', '--simulate', 'rust'))
    apk_row('main', 'armv7', 'rust', rust)

    # packages.py verifies InRelease, resolves the closure and checks each file.
    work = alpine.T
    subprocess.run([sys.executable, '-B', STUDY / 'packages.py', 'sysroot'], check=True)
    meta = {}
    for para in lzma.open(work / 'deb/Packages.xz', 'rt').read().split('\n\n'):
        row = dict(re.findall(r'^(Package|Version|SHA256|Filename): (.+)$', para, re.M))
        if row:
            meta[row['Package']] = row
    for name in (work / 'deb/sysroot.list').read_text().split():
        row = meta[name]
        add('deb', name, row['Version'], row['Filename'], work / 'deb' / (name + '.deb'))

    # Headers for the page view: the TV project's own locked receipts.
    rev = re.search(r'^rev=([0-9a-f]{40})$', (STUDY / 'wpe-build.sh').read_text(), re.M)[1]
    receipts = subprocess.check_output(['git', '-C', tv, 'show', rev + ':web/dependencies.lock'],
                                       text=True).splitlines()
    for package in ('libwpewebkit-2.0-dev', 'libwpe-1.0-dev', 'libgio-2.0-dev', 'libsoup-3.0-dev',
                    'libxkbcommon-dev'):
        [(digest, path)] = [line.split() for line in receipts if line.endswith('_armhf.deb')
                            and Path(line.split()[1]).name.startswith(package + '_')]
        name, version, _ = Path(path).name.split('_')
        file = store() / 'view' / Path(path).name
        if not (file.is_file() and sha(file) == digest):
            part = get(file, DEBIAN + path)
            assert sha(part) == digest, path
            part.replace(file)
        add('view', name, version, path, file)

    LOCK.write_text(HEADER + '\n' + '\n'.join(sorted(out)) + '\n')
    # Keep what was just downloaded and checked.
    for row in out:
        kind, name, version, _, _, path = row.split('\t')
        local, _ = place(kind, name, version, path)
        source = {'key': alpine.A / path, 'deb': work / 'deb' / (name + '.deb'),
                  'view': store() / local,
                  'alpine': alpine.A / (Path(path).name if path.startswith('releases/') else path)}[kind]
        target = store() / local
        target.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        if not target.exists():
            subprocess.run(['cp', '--reflink=auto', source, target], check=True)
    print(f'build.lock rows={len(out)}')


if __name__ == '__main__':
    os.umask(0o022)
    if sys.argv[1:2] == ['lock'] and len(sys.argv) == 3:
        lock(Path(sys.argv[2]).resolve())
    elif sys.argv[1:] == ['fetch']:
        fetch()
    elif sys.argv[1:] == ['link']:
        link(Path(os.environ['TMPDIR']).resolve())
    else:
        raise SystemExit(__doc__)
