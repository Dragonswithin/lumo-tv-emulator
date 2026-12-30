"""Keep only descendants of this project_step at nice 15 or below in priority."""
import os
from pathlib import Path
import sys
import time


def limit(pid):
    path = Path("/proc",str(pid),"task")
    try:
        for task in path.iterdir():
            try:
                thread=int(task.name)
                if os.getpriority(os.PRIO_PROCESS,thread)<15:
                    os.setpriority(os.PRIO_PROCESS,thread,15)
                if not os.sched_getaffinity(thread).issubset(cpus):
                    os.sched_setaffinity(thread,cpus)
                for child in (task/'children').read_text().split():
                    limit(child)
            except (FileNotFoundError, ProcessLookupError):
                pass
    except FileNotFoundError:
        pass


cpus=set(sorted(os.sched_getaffinity(0))[:16])
parent=os.getppid()
while os.getppid()==parent and not Path(os.environ['TMPDIR'],'close').exists():
    limit(parent)
    time.sleep(1)
