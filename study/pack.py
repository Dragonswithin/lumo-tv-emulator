"""Compare complete package sets, without removing files from the installed payload."""
import subprocess
from alpine import A, T, apk, groups

for group in ("ice-fox", "xfce-fox"):
    fs=T/("fs-"+group)
    target=T/(group+'.sqfs')
    if not fs.exists():
        subprocess.run(['cp','-a','--reflink=auto',A/'armv7',fs],check=True)
    seeds=groups[group]
    print(apk('add','--usermode','--no-scripts',*seeds.split(),root=fs).splitlines()[-1],flush=True)
    size=int(subprocess.check_output(['du','-sb',fs]).split()[0])
    with open(T/(group+'.log'),'w') as out:
        subprocess.run(['mksquashfs',fs,target,'-all-root','-comp','xz','-b','1M','-processors','4','-no-progress','-noappend'],stdout=out,check=True)
    print(group, 'bytes packed',target.stat().st_size,'installed',size,flush=True)
    if group == 'ice-fox':
        with open(T/'ice128log','w') as out:
            subprocess.run(['mksquashfs',fs,T/'ice128.sqfs','-all-root','-comp','xz','-b','128K','-processors','4','-no-progress','-noappend'],stdout=out,check=True)
