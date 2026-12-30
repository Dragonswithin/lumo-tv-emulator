"""Use matching signed Alpine Rust compilers and target libraries only in scratch."""
import subprocess
import re
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
from alpine import A, T, apk, base, curl, x

def host(*args):
    return subprocess.check_output([x/'lib/ld-musl-x86_64.so.1','--library-path',f'{x}/lib:{x}/usr/lib',
        x/'sbin/apk','--root',x,'--arch','x86_64','--repositories-file',A/'repos','--no-network',*args],text=True)

for repo in ('main', 'community'):
    path = f'{repo}/x86_64/APKINDEX.tar.gz'
    (A/path).parent.mkdir(parents=True,exist_ok=True)
    curl(f'{base}/{path}',A/path)
print(host('update'),flush=True)
pairs=re.findall(r'\) (?:Installing|Upgrading) (\S+) \((?:\S+ -> )?([^)]*)\)',host('add','--simulate','rust'))
skip={'gcc','binutils','gmp','isl26','jansson','libgcc-static','libgomp','mpc1','mpfr4'}
paths = [Path(f'main/x86_64/{name}-{ver}.apk') for name,ver in pairs if name not in skip]
print([p.name for p in paths],flush=True)

arm, = re.findall(r'\) Installing rust \(([^)]+)\)', apk('add','--simulate','rust'))
target = Path('main/armv7/rust-'+arm+'.apk')
print('Host package count', len(paths), 'target', target, flush=True)
with ThreadPoolExecutor(4) as pool:
    list(pool.map(lambda p: curl(f'{base}/{p}',A/p),paths+[target]))
host('verify',*(A/p for p in paths))
apk('verify',A/target)
folder = T/'compiler'
folder.mkdir(exist_ok=True)
for p in paths+[target]:
    include = ['usr/lib/rustlib'] if p==target else []
    subprocess.run(['tar','xzf',A/p,'--no-same-owner','--no-same-permissions',
        '--warning=no-unknown-keyword','-C',folder,'--exclude=.[A-Z]*','--exclude=.[a-z]*',*include],check=True)
