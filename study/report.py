"""Render the desktop decision sheet from the guest capture and numeric readings."""
import csv
import os
from pathlib import Path

from reportlab.lib.colors import HexColor
from reportlab.lib.utils import simpleSplit
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen import canvas

S = Path(__file__).resolve().parent
T = Path(os.environ['TMPDIR']).resolve()
if T.parent != Path('/var/tmp') or not T.name.startswith('project-step.') or T.stat().st_uid != os.getuid():
    raise ValueError('Use a private project_step')
with (S / 'readings.tsv').open() as f:
    samples = {r['run']: r for r in csv.DictReader(f, delimiter='\t')}
for key, name in [('r', 'DejaVuSans'), ('b', 'DejaVuSans-Bold')]:
    pdfmetrics.registerFont(TTFont(key, f'/usr/share/fonts/TTF/{name}.ttf'))

W, H = 640, 917
navy, muted, teal, pale, orange = '#102D42', '#425E71', '#00695C', '#E5F4EE', '#984A16'
c = canvas.Canvas(str(T / 'desktop.pdf'), pagesize=(W, H), invariant=True)
c.setTitle('Lumo Desktop   /   ARM guest study')
c.setAuthor('Lumo TV Emulator')


def box(x, y, w, h, color):
    c.setFillColor(HexColor(color))
    c.rect(x, H - y - h, w, h, fill=1, stroke=0)


def text(x, y, s, size=10, bold=False, color=navy, width=576, lines=1):
    font = 'b' if bold else 'r'
    wrapped = simpleSplit(s, font, size, width)
    if len(wrapped) > lines:
        raise ValueError((len(wrapped), s))
    c.setFillColor(HexColor(color))
    c.setFont(font, size)
    for i, line in enumerate(wrapped):
        c.drawString(x, H - y - i * size * 1.4, line)


box(0, 0, W, 117, navy)
text(32, 25, 'LUMO    /    DESKTOP STUDY        •        30 DEC 2026        /        ARMv7 GUEST', 9, True, '#99E2CA')
text(32, 62, 'Wayland at 720p', 28, True, '#ffffff')
text(32, 85, 'Use labwc with the LXQt panel and apps, installed once on ext4. Keep 1080p as “Sharper text”', 11, False, '#ffffff')
text(32, 102, 'because dragging slows to 21 fps. Leave Internet out of Start until the remaining limits are in place.', 11, False, '#ffffff')
c.drawImage(str(S / 'visit/menu.png'), 32, H - 455, 576, 324)
text(32, 472, 'Guest display at 1280 × 720     /     Start, PCManFM-Qt and CorePad with sample files', 9, False, muted)
text(32, 503, 'How the desktop feels', 15, True)
cols = [38, 202, 286, 375, 472, 543]
for x, title in zip(cols, ('Guest run', 'Files visible', 'With Files', '3 windows', 'Drag', 'Scroll')):
    text(x, 524, title, 9, True, muted)
for i, (name, label) in enumerate([('official1280', '720p first run'), ('installed1280', '720p repeat'),
                                   ('official1920', '1080p repeat')]):
    r = samples[name]
    y = 547 + i * 24
    if i == 1:
        box(32, y - 16, 576, 23, pale)
    fields = (label, f"{float(r['files_s']):.2f} s", f"{int(r['files_KiB']) / 1024:.1f} MiB",
              f"{int(r['work_KiB']) / 1024:.1f} MiB", f"{float(r['motion_fps']):.1f} fps",
              f"{float(r['scroll_fps']):.1f} fps")
    for j, (x, value) in enumerate(zip(cols, fields)):
        missed = j == 1 and i == 0 or i == 2 and j in (4, 5)
        text(x, y, value, 10, i == 1 or missed, orange if missed else teal if i == 1 else navy)
text(32, 620, 'The first run missed the 10 s goal. Reopening a paused session took 26 ms and kept the unsaved text.', 10)
text(32, 636, 'Home and Exit pause the desktop. A power cut, crash or forced close can still lose unsaved work.', 10)
text(32, 668, 'Space and memory', 15, True)
text(32, 690, 'The desktop archive was 122.3 MB, above the 100 MB target. The installed files used 442 MiB of disk', 10)
text(32, 706, 'blocks. At 720p all three windows fit within 120 MB of process memory. The browser has a separate', 10)
text(32, 722, '256 MiB budget for two live tabs. The guard stopped a runaway page and the other tab kept scrolling.', 10)
text(32, 753, 'Browser preview', 15, True)
text(32, 774, 'In a separate 1080p WebKit test, plain and medium pages first moved in 105 and 114 ms and scrolled', 10)
text(32, 790, 'at 27.5 and 16.8 fps. The heavy page was readable in 8.8 s but showed only three changes in 13.2 s.', 10)
text(32, 806, 'These were local samples. General browsing and a guaranteed reserve for the rest of the TV remain open.', 10)
box(0, 833, W, 84, '#eff4f7')
text(32, 853, 'Alpine 3.25.1  /  TV kernel 3.10  /  four simulated Cortex-A9 cores  /  no swap', 9, True, muted)
text(32, 870, 'Times use the guest clock. Memory is proportional set size across desktop processes. Frame rates count changed', 9, False, muted)
text(32, 884, 'frames in a 60 Hz input trial. The emulator estimates CPU speed from measurements on the TV. Real display scaling,', 9, False, muted)
text(32, 898, 'graphics acceleration and end-to-end TV timing are still unverified.', 9, False, muted)
c.showPage()
c.save()
