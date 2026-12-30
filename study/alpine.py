"""Verify the Alpine release, and let its own apk resolve and verify armv7 files."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import re
import subprocess
import sys
import tarfile

T = Path(os.environ["TMPDIR"])
assert T.parent == Path("/var/tmp") and T.name.startswith("project-step.")
version = '3.25.1'
A = T/'alpine'
A.mkdir(exist_ok=True)
os.chdir(A)
os.environ['GNUPGHOME'] = str(T/'gpg')
(T/'gpg').mkdir(mode=0o700, exist_ok=True)
base = 'https://dl-cdn.alpinelinux.org/alpine/v'+version.rsplit('.',1)[0]
key = '0482D84022F52DF1C4E7CD43293ACD0907D9495A'


def curl(url, dest):
    path = Path(dest)
    if not path.exists():
        part = Path(str(path)+'.part')
        subprocess.run(['curl','-fsS','--max-time','180','-o',part,url],check=True)
        part.replace(path)


curl('https://alpinelinux.org/keys/ncopa.asc','ncopa.asc')
subprocess.run(['gpg','--batch','--import','ncopa.asc'],stderr=subprocess.DEVNULL,check=True)
for arch in ('armv7','x86_64'):
    root = 'alpine-minirootfs-'+version+'-'+arch+'.tar.gz'
    for name in (root,root+'.asc'):
        curl(f'{base}/releases/{arch}/{name}',name)
    r = subprocess.run(['gpg','--batch','--status-fd=1','--verify',root+'.asc',root],
                       capture_output=True,text=True,check=True)
    assert f'[GNUPG:] VALIDSIG {key} ' in r.stdout
    print('Verified',root,Path(root).stat().st_size,flush=True)
    if not Path(arch).is_dir():
        Path(arch).mkdir()
        subprocess.run(['tar','xzf',root,'--no-same-owner','-C',arch],check=True)

x=A/'x86_64'
def apk(*args,root=A/'armv7'):
    return subprocess.check_output([x/'lib/ld-musl-x86_64.so.1','--library-path',f'{x}/lib:{x}/usr/lib',
        x/'sbin/apk','--root',root,'--arch','armv7','--repositories-file',A/'repos','--no-network',*args],text=True)

repos = ('main','community')
Path('repos').write_text(''.join(str(A/k)+'\n' for k in repos))
for k in repos:
    directory=Path(k)/'armv7'
    directory.mkdir(exist_ok=True,parents=True)
    curl(f'{base}/{directory}/APKINDEX.tar.gz',directory/'APKINDEX.tar.gz')
print(apk('update'),flush=True)
entries={}
for repo in repos:
    with tarfile.open(repo+'/armv7/APKINDEX.tar.gz') as index:
        for item in index.extractfile('APKINDEX').read().decode().split('\n\n'):
            row = dict(re.findall('^([A-Za-z]):(.*)$',item,re.M))
            if not row: continue
            entries[row['P'],row['V']] = (repo,int(row['S']),int(row['I']))
shared = 'bash dbus-x11 font-dejavu xkeyboard-config'
xs = shared+' xvfb xkbcomp xterm xsetroot libxtst xfe xfe-xfw xfe-xfi'
groups = {
    'ice-fox':xs+' icewm',
    'xfce-fox':xs+' xfwm4 xfce4-session xfce4-panel xfdesktop xfce4-settings adwaita-icon-theme gdk-pixbuf-loaders',
    'gtk':'thunar mousepad pcmanfm shared-mime-info strace',
    'lab':'bash dbus font-dejavu xkeyboard-config labwc foot yambar swayimg',
    'diagnose':'wlr-randr wlrctl wayland-utils grim wtype fuzzel gtk-layer-shell swaybg labwc-doc yambar-doc wayland-protocols',
    'clients':'feh yazi file font-nerd-fonts-symbols nano helix qterminal qt6-qtbase-wayland pcmanfm-qt qt6-qtwayland ristretto',
    'living':'labwc dbus bash font-dejavu xkeyboard-config lxqt-panel lxqt-menu-data pcmanfm-qt qt6-qtbase-wayland qt6-qtwayland lximage-qt qterminal corepad lxqt-qtplugin qt6-qtsvg breeze-icons shared-mime-info file',
    'appearance':'lxqt-themes kvantum-qt6 kvantum-themes',
    'tools':'wayland-dev libxkbcommon-dev musl-dev libgcc libx11-dev libxfixes-dev libxtst-dev libxdamage-dev libxext-dev',
}


def install():
    packages={}
    runtime=set()
    for group, seeds in groups.items():
        result = apk('add','--simulate',*seeds.split())
        lines=re.findall(r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)',result)
        assert lines,group
        selected=[]
        for name,version in lines:
            repo,size,installed=entries[name,version]
            path=f'{repo}/armv7/{name}-{version}.apk'
            packages[path]=size
            selected.append(f'{name}\t{version}\t{size}\t{installed}\t{path}\n')
        Path(group+'.tsv').write_text(''.join(selected))
        if group != 'tools': runtime.update(seeds.split())
        print(group,len(lines),sum(entries[n][1] for n in lines),sum(entries[n][2] for n in lines),flush=True)
    result = apk("add","--simulate",*sorted(runtime))
    for name,version in re.findall(r"\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)",result):
        repo,size,installed=entries[name,version]
        packages[f"{repo}/armv7/{name}-{version}.apk"]=size
    def download(pair):
        path,size=pair
        try:
            curl(f'{base}/{path}',path)
        except subprocess.CalledProcessError: return path
        if Path(path).stat().st_size!=size: return path
    with ThreadPoolExecutor(5) as workers:
        bad=list(filter(None,workers.map(download,packages.items())))
    if bad: sys.exit('Unavailable from selected index: '+' '.join(bad))
    if 'download' in sys.argv: sys.exit()
    # The signed package index binds package identity and hashes. Verify signatures
    # of the individual APKs as well, then install with all maintainer scripts off.
    items = sorted(packages)
    for i in range(0,len(items),64):
        apk('verify',*(str(A/p) for p in items[i:i+64]))
    print('APKs verified',len(items),flush=True)
    roots = [('aroot',runtime),('asys',groups['tools'].split())]
    for folder,names in roots:
        root=T/folder
        if not root.exists():
            subprocess.run(['cp','-a','--reflink=auto',A/'armv7',root],check=True)
        print(apk('add','--no-scripts','--usermode',*sorted(names),root=root).splitlines()[-1])


if __name__ == '__main__':
    install()
