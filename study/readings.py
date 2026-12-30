"""Tabulate numeric samples from this study. Never copy a guest log into the repo."""
import csv
from pathlib import Path
import re
import sys

out = csv.writer(sys.stdout, delimiter='\t', lineterminator='\n')
out.writerow("""run limit_MiB server_s first_color_s WM_s files_s editor_wait_s
    desktop_KiB files_KiB editor_KiB work_KiB files_cgroup_KiB
    idle_cpu_s idle_elapsed_s motion_cpu_s motion_elapsed_s
    motion input_Hz changed_frames motion_s motion_fps motion_bytes_per_frame
    scroll_frames scroll_s scroll_fps scroll_bytes_per_frame""".split())


def fields(line):
    return dict(re.findall(r'(\w+)=([.\w]+)', line))


for name in sys.argv[1:]:
    data = Path(name).read_text()
    clocks = [float(v) for v in re.findall(r'^\d+\.\d+$', data, re.M)]
    # qt.sh did not print a cap or a first-colour marker. Its timestamps
    # are compositor ready, panel ready, Files mapped and editor mapped.
    limit = re.search(r'^\d{8,}$', data, re.M)
    budget = int(limit[0]) // 1048576 if limit else '-'
    meters = [fields(re.search('^'+key+' .*', data, re.M)[0])
              for key in ('desktop', 'files', 'editor', 'work')]
    stamps = re.findall(r'^ticks ([.\d]+) cpu=([.\d]+)', data, re.M)
    assert len(stamps) == 4 and all(m['fails'] == '0' for m in meters)
    phases = [f'{float(stamps[i+1][j])-float(stamps[i][j]):.3f}'
              for i in (0, 2) for j in (1, 0)]
    motion = re.search('^(drag|slide) .*', data, re.M)
    scroll = re.search('^scroll .*', data, re.M)
    table = [fields(m[0]) for m in (motion, scroll)]
    for f in table:
        assert abs(float(f['fps']) - int(f['frames'])/float(f['seconds'])) < .02
        assert int(f['bytes']) // int(f['frames']) == int(f['bytes_per_frame'])
    if 'q-panel' in data and 'q-editor' in data:
        times = [clocks[1], None, clocks[2], clocks[3]]
        editor = '-'
    elif 'source=screencopy' in data:
        times = [clocks[1], clocks[2], None, clocks[3]]
        editor = f'{clocks[5]-clocks[4]:.3f}'
    else:
        times = clocks[1:5]
        editor = re.findall('^wait ([.0-9]+)', data, re.M)[1]
    out.writerow([Path(name).name, budget, *[f'{c-clocks[0]:.3f}' if c else '-' for c in times],
                  editor,
                  *[m['pss_kib'] for m in meters], meters[1]['cgroup_kib'],
                  *phases, motion[1], int(table[0]['ticks'])//3,
                  *[f[k] for f in table for k in ('frames','seconds','fps','bytes_per_frame')]])
