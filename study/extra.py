"""Optional private desktop staging. Only 'lock' consults Alpine repositories.

Inside a project_step, run lock PACKAGE... after alpine.py, then install [LOCK].
Only delete removes the staged copy. No command installs on the host or a TV.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HEADER = 'source\tname\tversion\tbytes\tsha256'
RELEASE = '3.25.1'
SIGNER = '0482D84022F52DF1C4E7CD43293ACD0907D9495A'
ARCHES = ('armv7', 'x86_64')
WORD = re.compile(r'[a-zA-Z0-9][a-zA-Z0-9_.+-]*')
MARKER = 'desktop-extra-v1\n'


def scratch():
    path = Path(os.environ['TMPDIR'])
    if (path.parent != Path('/var/tmp') or not path.name.startswith('project-step.')
            or path.resolve() != path or not path.is_dir()
            or path.stat().st_uid != os.getuid() or path.stat().st_mode & 0o077):
        raise ValueError('Expected private project_step scratch')
    return path


def filename(source, name, version):
    if source == 'release' and name in ARCHES and version == RELEASE:
        return f'alpine-minirootfs-{version}-{name}.tar.gz'
    if source in ('main', 'community') and WORD.fullmatch(name) and WORD.fullmatch(version):
        return f'{source}/armv7/{name}-{version}.apk'
    raise ValueError('Unknown package or release')


def digest(path):
    if not path.is_file() or path.resolve() != path:
        raise ValueError(f'Expected cached regular file {path.name}')
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def check(cache, text):
    lines = text.splitlines()
    if not lines or lines[0] != HEADER:
        raise ValueError('Unknown lock format')
    roots, packages = {}, {}
    for row in lines[1:]:
        source, name, version, size, sha = row.split('\t')
        path = cache / filename(source, name, version)
        if digest(path) != sha or str(path.stat().st_size) != size:
            raise ValueError(f'Lock mismatch for {name}')
        table = roots if source == 'release' else packages
        if name in table:
            raise ValueError(f'Duplicate {name}')
        table[name] = (version, path)
    if set(roots) != set(ARCHES) or not packages:
        raise ValueError('Incomplete desktop lock')
    return {k: v[1] for k, v in roots.items()}, packages


def lock(tmp, seeds):
    if not all(WORD.fullmatch(name) for name in seeds):
        raise ValueError('Expected bare Alpine package names')
    # This import verifies the releases and signed repository indexes. It
    # changes directory and can download them. Never import during install.
    import alpine
    if alpine.version != RELEASE or alpine.key != SIGNER or alpine.T != tmp:
        raise ValueError('Unexpected Alpine release or scratch path')
    result = alpine.apk('add', '--simulate', *sorted(set(seeds)))
    chosen = re.findall(r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)', result)
    if not chosen:
        raise ValueError('No extra packages selected')
    rows = [('release', arch, RELEASE) for arch in ARCHES]
    paths = []
    for name, version in sorted(chosen):
        repo, size, _ = alpine.entries[name, version]
        row = (repo, name, version)
        path = alpine.A / filename(*row)
        if path.stat().st_size != size:
            raise ValueError(f'Wrong APK size for {name}')
        paths.append(str(path))
        rows.append(row)
    alpine.apk('verify', *paths)
    lines = [HEADER]
    for row in rows:
        path = alpine.A / filename(*row)
        lines.append('\t'.join((*row, str(path.stat().st_size), digest(path))))
    out = tmp / 'desktop.lock'
    with out.open('x') as f:
        f.write('\n'.join(lines) + '\n')
    print(out, len(paths), 'APKs')


def releases(work, cache, archives):
    # Use a fresh keyring and fresh signed roots. The cache can contain other
    # experiments or newer index files, none of which enter the installation.
    gnupg = work / 'gnupg'
    gnupg.mkdir(mode=0o700)
    gpg = ['gpg', '--homedir', gnupg, '--batch', '--no-auto-key-retrieve']
    subprocess.run([*gpg, '--import', cache/'ncopa.asc'], check=True)
    for arch, path in archives.items():
        status = subprocess.check_output([*gpg, '--status-fd=1', '--verify',
                                          str(path)+'.asc', path], text=True)
        if f'[GNUPG:] VALIDSIG {SIGNER} ' not in status:
            raise ValueError(f'Unexpected release signer for {arch}')
        dest = work / arch
        dest.mkdir()
        subprocess.run(['tar', 'xzf', path, '--no-same-owner', '-C', dest], check=True)


def installed(root):
    db = (root/'lib/apk/db/installed').read_text()
    return dict(re.findall(r'^P:(.+)\nV:(.+)$', db, re.MULTILINE))


def profile(root):
    """Install just the Breeze Dark artwork opened by our clients at both scales."""
    study = Path(__file__).resolve().parent
    icons = root/'usr/share/icons'
    dark = icons/'breeze-dark'
    out = icons/'selected'
    for name in (study/'icons.txt').read_text().splitlines():
        # Expose the same filled artwork at both scale factors. Qt otherwise
        # picks outline glyphs from the high-density alias of the 16px set.
        src = {'mimetypes/16@3x/inode-directory.svg': 'mimetypes/64/inode-directory.svg',
               'mimetypes/16@3x/text-plain.svg': 'mimetypes/64/text-plain.svg',
               'places/22@3x/user-home.svg': 'places/48/user-home.svg'}.get(name, name)
        path = (dark/src).resolve(strict=True)
        if not path.is_relative_to(icons) or Path(name).is_absolute() or '..' in Path(name).parts:
            raise ValueError('Invalid artwork path')
        (out/name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, out/name)
    for old in (dark, icons/'breeze'):
        shutil.rmtree(old)
    out.rename(dark)
    # The taskbar also asks for the Wayland app ID. Use the same artwork as
    # Start, including when the application publishes its own hicolor logo.
    for name, source in [('pcmanfm-qt', 'apps/48/system-file-manager'),
                         ('qterminal', 'apps/48/utilities-terminal'),
                         ('cc.cubocore.CorePad', 'apps/48/accessories-text-editor'),
                         ('lximage-qt', 'mimetypes/64/image-x-generic')]:
        shutil.copyfile(dark/(source+'.svg'), dark/f'apps/48/{name}.svg')
    for item in (icons/'hicolor').glob('*/apps/*'):
        if item.is_file() or item.is_symlink():
            item.unlink()
    # Cross-installation disables maintainer scripts. Generate their
    # architecture-neutral lookup databases from this root only.
    share = root/'usr/share'
    subprocess.run(['update-mime-database', share/'mime'], check=True,
                   env={**os.environ, 'XDG_DATA_DIRS': str(share)})
    for name in ['pcmanfm-qt', 'qterminal', 'cc.cubocore.CorePad', 'lximage-qt']:
        shutil.copyfile(dark/f'apps/48/{name}.svg', icons/f'hicolor/scalable/apps/{name}.svg')
    subprocess.run(['gtk-update-icon-cache', '-fqt', icons/'hicolor'], check=True)
    for source, dest in [('profile.sh', 'lumo-profile'), ('session.sh', 'lumo-session'),
                         ('return.sh', 'lumo-return')]:
        target = root/'usr/local/bin'/dest
        shutil.copyfile(study/source, target)
        target.chmod(0o755)


def provision(work, cache, text):
    archives, packages = check(cache, text)
    releases(work, cache, archives)
    root, tools = work/'armv7', work/'x86_64'
    empty = work/'no-repositories'
    empty.touch()
    apk = [tools/'lib/ld-musl-x86_64.so.1', '--library-path', f'{tools}/lib:{tools}/usr/lib',
           tools/'sbin/apk', '--root', root, '--arch', 'armv7', '--no-network',
           '--repositories-file', empty]
    files = [path for _, path in packages.values()]
    expected = installed(root)
    expected.update((name, version) for name, (version, _) in packages.items())
    subprocess.run([*apk, 'verify', *files], check=True)
    subprocess.run([*apk, 'add', '--usermode', '--no-scripts', *files], check=True)
    if installed(root) != expected:
        raise ValueError('Installed package set differs from lock')
    # Use the same unprivileged desktop user as session.rs. Only the guest sets
    # ownership. There is no host account, bind mount, or shared home folder.
    for mount in ('dev', 'proc', 'tmp', 'run', 'home'):
        (root/mount).mkdir(exist_ok=True)
        if (root/mount).is_symlink():
            raise ValueError(f'Invalid mount point {mount}')
    (root/'home/Home').mkdir(mode=0o700)
    (root/'usr/local/bin').mkdir(parents=True, exist_ok=True)
    for target, line in [('passwd', 'Home:x:7349:7349:Home:/home/Home:/bin/bash'),
                         ('group', 'Home:x:7349:')]:
        with (root/'etc'/target).open('a') as f:
            f.write(line+'\n')
    (root/'etc/machine-id').write_text('bbbb0000000000000000000000000001\n')
    (root/'var/lib/dbus').mkdir(parents=True, exist_ok=True)
    (root/'var/lib/dbus/machine-id').symlink_to('../../../etc/machine-id')
    for path in root.rglob('*'):
        if not path.is_symlink() and path.is_file() and path.stat().st_mode & 0o6000:
            path.chmod(path.stat().st_mode & 0o777)
    profile(root)
    # Alpine splits the Perl launcher from mosh-client. The launcher APK
    # depends on both binaries. Only the client belongs in this image.
    (root/'usr/bin/mosh-server').unlink(missing_ok=True)
    return root


def install(text):
    tmp = scratch()
    target = tmp/'desktop-extra'
    if os.path.lexists(target):
        raise FileExistsError('Desktop staging already exists')
    with tempfile.TemporaryDirectory(dir=tmp) as build:
        work = Path(build)
        root = provision(work, tmp/'alpine', text)
        staged = work/'desktop-extra'
        staged.mkdir(mode=0o700)
        (staged/'desktop.lock').write_text(text)
        (staged/'owner').write_text(MARKER)
        root.rename(staged/'root')
        staged.rename(target)
    print(target/'root')


def delete(*, reset=False):
    target = scratch()/'desktop-extra'
    if not os.path.lexists(target):
        return
    marker = target/'owner'
    if (target.is_symlink() or not target.is_dir() or not marker.is_file()
            or marker.is_symlink() or marker.read_text() != MARKER):
        raise ValueError('Refusing to remove an unrecognized directory')
    if not reset:
        shutil.rmtree(target)
        return
    home = target/'root/home/Home'
    if home.resolve() != home or not home.is_dir():
        raise ValueError('Invalid personal directory')
    shutil.rmtree(home)
    home.mkdir(mode=0o700)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest='action', required=True)
    actions.add_parser('lock').add_argument('seeds', nargs='+')
    actions.add_parser('install').add_argument('manifest', nargs='?', type=Path)
    actions.add_parser('delete')
    actions.add_parser('reset')
    args = parser.parse_args()
    tmp = scratch()
    if args.action == 'lock':
        lock(tmp, args.seeds)
    elif args.action == 'install':
        install((args.manifest or tmp/'desktop.lock').read_text())
    else:
        delete(reset=args.action == 'reset')
