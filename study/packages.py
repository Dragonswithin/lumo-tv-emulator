"""Fetch the Bookworm armhf dependency sets into private project_step scratch only."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import lzma
import os
from pathlib import Path
import re
import subprocess
import sys

work = Path(os.environ['TMPDIR'])
assert work.parent == Path('/var/tmp') and work.name.startswith('project-step.')
dest = work / 'deb'
dest.mkdir(exist_ok=True)
os.chdir(dest)
os.environ['GNUPGHOME'] = str(work / 'gpg')
(work / 'gpg').mkdir(mode=0o700, exist_ok=True)
archive = 'https://deb.debian.org/debian/'
fingerprint = 'B8B80B5B623EAB6AD8775C45B7C5D7D6350947F8'


def fetch(url, path, digest=None):
    path = Path(path)
    if not path.exists():
        subprocess.run(['curl', '--fail', '--silent', '--show-error', '--max-time', '180', '-o', str(path)+'.part', url], check=True)
        Path(str(path)+'.part').replace(path)
    if digest and hashlib.file_digest(path.open('rb'), 'sha256').hexdigest() != digest:
        raise RuntimeError(f'invalid checksum {path}')


fetch('https://ftp-master.debian.org/keys/archive-key-12.asc', 'archive.asc')
subprocess.run(['gpg', '--batch', '--import', 'archive.asc'], stderr=subprocess.DEVNULL, check=True)
fetch(archive+'dists/bookworm/InRelease', 'InRelease')
sig = subprocess.run(['gpg','--batch','--status-fd','1','--verify','InRelease'], capture_output=True, text=True)
assert any(s.startswith('[GNUPG:] VALIDSIG ') and s.endswith(' '+fingerprint) for s in sig.stdout.splitlines())
meta = Path('InRelease').read_text()
assert '\nCodename: bookworm\n' in meta
rel = 'main/binary-armhf/Packages.xz'
digest, = re.findall(r'^ ([a-f0-9]{64}) +\d+ '+re.escape(rel)+'$',meta,re.M)
fetch(archive+'dists/bookworm/'+rel, 'Packages.xz', digest)
print('Verified Bookworm',re.search('^Date: (.+)',meta,re.M)[1], digest,flush=True)
pkgs, provides = {}, {}
for para in lzma.open('Packages.xz','rt').read().split('\n\n'):
    if not para: continue
    row = dict(re.findall('^(Package|Version|Depends|Pre-Depends|Provides|Size|SHA256|Filename): (.+)$',para,re.M))
    name = row['Package']
    pkgs[name] = row
    for p in row.get('Provides','').split(', '):
        if p: provides.setdefault(p.split()[0],[]).append(name)
shared = 'xvfb xkb-data x11-xkb-utils xfonts-base xfonts-utils xterm fonts-dejavu-core dbus-x11 dbus-daemon adwaita-icon-theme hicolor-icon-theme librsvg2-common shared-mime-info libglib2.0-bin gsettings-desktop-schemas busybox-static bash coreutils procps'.split()
groups = {'ice':shared+'icewm pcmanfm mousepad x11-xserver-utils'.split(),
          # Only what the desktop image's page view and launcher compile against.
          'sysroot':'libc6-dev libgcc-12-dev libseccomp-dev'.split(),
          'tools':'libc6-dev libgcc-12-dev libseccomp-dev libx11-dev libxdamage-dev libxfixes-dev libxtst-dev libxext-dev'.split()}
prefer={'default-dbus-session-bus':'dbus-x11','dbus-session-bus':'dbus-x11','libgl1-mesa-glx':'libgl1',
        'polkitd':'polkitd','x-terminal-emulator':'xterm','debconf-2.0':'debconf','logind':'libpam-elogind'}
def closure(queue):
    todo = list(queue)
    got=set(todo)
    for name in todo:
        if name not in pkgs: print('MISSING',name); continue
        for key in ('Depends','Pre-Depends'):
            for group in pkgs[name].get(key,'').split(','):
                if not group.strip(): continue
                opts = [x.strip().split()[0].split(':')[0] for x in group.split('|')]
                if any(n in got or got.intersection(provides.get(n,())) for n in opts): continue
                choices = [prefer.get(n,n) for n in opts if prefer.get(n,n) in pkgs] or [p for n in opts for p in provides.get(n,[])]
                if not choices: raise ValueError((name,group))
                n = choices[0]
                if n not in got:
                    got.add(n)
                    todo.append(n)
    return sorted(got.intersection(pkgs))
all_debs=set()
for key, seeds in groups.items():
    names = closure(seeds)
    (dest/(key+'.list')).write_text(''.join(n+'\n' for n in names))
    print(key,len(names),sum(int(pkgs[n]['Size']) for n in names), 'systemd:', 'systemd' in names,flush=True)
    if key in sys.argv[1:]: all_debs.update(names)

def download(name):
    row=pkgs[name]
    try: fetch(archive+row['Filename'],name+'.deb',row['SHA256'])
    except subprocess.CalledProcessError: return name

with ThreadPoolExecutor(8) as pool:
    failed=list(filter(None,pool.map(download,sorted(all_debs))))
if failed: sys.exit('Download failed: '+' '.join(failed))
if all_debs:
    print('verified', len(all_debs), 'packages')
    Path('verified.tsv').write_text(''.join(f"{n}\t{pkgs[n]['Version']}\t{pkgs[n]['SHA256']}\n" for n in sorted(all_debs)))
