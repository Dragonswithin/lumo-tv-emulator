"""Size complete browser-free sets. Main/Community packages are already verified."""
import subprocess
import sys
from alpine import A, T, apk, groups

ice = groups['ice-fox'].replace('xfe-xfi', 'feh')
base = groups['lab'] + ' swaybg'
variants = {'ice-feh':ice, 'files':base+' yazi file font-nerd-fonts-symbols nano',
            'qt':base+' pcmanfm-qt qt6-qtbase-wayland qt6-qtwayland mousepad'}
for name, names in variants.items():
    if len(sys.argv)>1 and name not in sys.argv[1:]: continue
    root = T/('set-'+name)
    subprocess.run(['cp','-a','--reflink=auto', A/'armv7',root],check=True)
    print(apk('add','--usermode','--no-scripts',*names.split(),root=root).splitlines()[-1],flush=True)
    path = T/(name+'.sqfs')
    with open(T/(name+'.log'),'w') as out:
        subprocess.run(['mksquashfs',root,path,'-all-root','-comp','xz','-b','1M','-processors','2','-no-progress','-noappend'],stdout=out,check=True)
    print(name, 'bytes packed',path.stat().st_size,'installed', subprocess.check_output(['du','-sb',root]).split()[0].decode(),flush=True)
