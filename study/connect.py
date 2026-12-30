"""Keep exactly one disposable guest alive, offline. Run the lab commands inside its private network."""
import os
from pathlib import Path
import runpy
import subprocess
import sys
import time

rig = Path(os.environ['SNAP']) / 'rig'
sys.path.insert(0, str(rig))
if sys.argv.pop(1) == 'session':
    runpy.run_path(str(rig / 'session.py'), run_name='__main__')
else:
    sys.argv.append('one')
    from guest import SSH
    t = Path(os.environ['TMPDIR'])
    (t/'ready').touch()
    while not (t/'stop').exists():
        if not (t/'command').exists():
            time.sleep(.08)
            continue
        cmd = (t/'command').read_text()
        (t/'command').unlink()
        with (t/'reply').open('wb') as f:
            code = subprocess.run(SSH+['PATH=/bin:/system/bin:/usr/bin:/sbin; '+cmd],
                    stdin=open(t/'in','rb'),stdout=f,stderr=open(t/'errors','wb')).returncode
        (t/'finished').write_text(str(code))
