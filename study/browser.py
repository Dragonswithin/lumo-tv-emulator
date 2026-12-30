"""Synthetic offline pages for web.py's authenticated local controller release.

In the existing private project_step, after prepare.sh and before guest.sh,
stage the controller once, add these three ordinary offline apps and compile
only the measurement receiver. The guest has no route to the Internet.

    cd "$TMPDIR"
    S="$E/study"
    python3 -B "$S/web.py" "$TMPDIR/web-data"
    python3 -B "$S/browser.py" "$TMPDIR/web-data"
    clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -fuse-ld=lld \
      --gcc-toolchain="$PWD/sysroot/usr" --sysroot="$PWD/sysroot" \
      -Wl,--threads=4 -Wall -O2 -static "$S/browser.c" -o web-data/browser

The default guest.sh branch copies web-data into /data. For the EXTRA guest
copy web-data/. into the private bench-add/ instead before starting. Once the
guest is ready, run each visit separately. Replace 610 with 810 for idle.

    for page in plain medium heavy
    do
        bash "$S/ask.sh" "/data/browser 610 $page" </dev/null
    done

All timings use the guest's monotonic clock. Each controller starts afresh.
Later visits can share cached engine pages. The first readable frame has the
expected header at (8,32), white title and dark body text pixels and ruler
position zero. A green marker at (40,40) also confirms the load event and
all local image dimensions. The heavy page draws 72 charts before load.
The received Down key triggers 4 seconds of scrolling by 1,920 pixels.
Two successive static eight-pixel swatches at (8,132) and (8,140) must
encode consecutive integers above RGB 315000. Only forward changes count.
The four-second FPS includes all time from the key through frame reception
and excludes late arrivals. The separate final time includes the last frame.
Counts cover received WebKit paints before desktop placement or panel
exchange. Memory covers the controller and its cgroup, excluding the probe.
The page process exits with code 3 on input EOF in this viewer release.

Running with --diagnostics instead adds plain-probe, medium-probe,
heavy-probe, light and pressure. These can coexist with the originals.
The three probes keep the original layout and images. At the end of the
scroll a small strip reports callback counts and performance.now() deltas.
The synchronous layout read can cost time. Compare to the unmodified pages
using browser.c --cpu. 'light' is a combined painting control with smaller
predecoded images and no box shadows. Only the separate Rust tab harness
should load 'pressure', under its private memory cgroup.
"""
import json
import os
from pathlib import Path
import struct
import sys
import zlib

from web import digest, put


def picture(i, w, h):
    """Unique, deterministic three-band hills, encoded using standard PNG chunks."""
    def chunk(name, data):
        return (struct.pack('>I', len(data)) + name + data
                + struct.pack('>I', zlib.crc32(name + data)))

    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(0, w, 8):
            if y > h * 3 // 4 - abs(x - i * 13 % w) // 8:
                rgb = (25, 88 + i % 49, 63)
            elif y > h // 3 + abs(x - i * 29 % w) // 5:
                rgb = (38, 119 + i % 74, 120)
            else:
                rgb = (89 + i % 97, 155 + 68 * y // h, 214)
            rows.extend(bytes(rgb) * 8)
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) +
            chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


STYLE = """
<style>
body{margin:0;color:#173251;background:#edf3f9;font:24px/1.42 sans-serif}
header{position:fixed;top:0;left:0;right:0;height:96px;line-height:96px;
  padding-left:88px;color:white;font-size:38px;z-index:1}
#ready{position:absolute;top:24px;left:22px;width:40px;height:40px}
main{margin:0 76px;padding-top:124px}
p{max-width:1300px}
article{background:white;margin-bottom:22px;padding:24px;border-radius:12px}
.medium article{display:flex;gap:32px}
.heavy{display:grid;grid-template-columns:repeat(3,1fr);gap:16px}
.heavy article{box-shadow:0 3px 14px #a6bdce}
img,canvas{display:block;max-width:100%}
.heavy img{width:100%;height:210px;object-fit:cover}
aside{position:absolute;top:128px;left:0;width:16px}
i{display:block;height:8px}
</style>
"""

SCRIPT = """
<script>
for (const [i,c] of [...document.querySelectorAll('canvas')].entries()) {
  const g = c.getContext('2d');
  g.beginPath();
  for (let j=0;j<500;j++) g.lineTo(j, 48+30*Math.sin((i+j)/32)+10*Math.cos(j/9));
  g.strokeStyle='#ac5429'; g.lineWidth=3; g.stroke();
}
addEventListener('load', () => {
  document.querySelector('#ready').style.background =
    [...document.images].every(im => im.naturalWidth > 0) ? '#43d584' : '#e40000';
});
addEventListener('keydown', e => {
  if (e.key !== 'ArrowDown') return;
  e.preventDefault();
  const start=performance.now();
  function tick() {
    const step=Math.min(240, Math.floor((performance.now()-start)*60/1000));
    scrollTo(0,step*8);
    if(step<240) requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);
}, {once:true});
</script>
"""


PROBE = """
const strip = document.createElement('canvas');
strip.width=72; strip.height=8;
strip.style.cssText='position:fixed;right:8px;top:16px;z-index:2';
document.body.appendChild(strip);
const ink=strip.getContext('2d');
let decode=0;
addEventListener('load', async () => {
  let valid = [...document.images].every(im => im.naturalWidth > 0);
  if (valid && PREDECODE) {
    const begin = performance.now();
    try { await Promise.all([...document.images].map(im => im.decode())); }
    catch { valid=false; }
    decode=performance.now()-begin;
  }
  document.querySelector('#ready').style.background=valid ? '#43d584' : '#e40000';
});
addEventListener('keydown', e => {
  if (e.key !== 'ArrowDown') return;
  e.preventDefault();
  const start=performance.now();
  let ticks=0, previous=start, gap=0, first=0, scroll=0, layout=0, body=0;
  function tick() {
    const now=performance.now();
    if (!ticks++) first=now-start;
    gap=Math.max(gap,now-previous);
    previous=now;
    const step=Math.min(240,Math.floor((now-start)*60/1000));
    const before=performance.now();
    scrollTo(0,step*8);
    const after=performance.now();
    if (document.documentElement.offsetHeight < 1920) throw Error('Short page');
    const end=performance.now();
    scroll+=after-before;
    layout+=end-after;
    body+=end-now;
    if (step<240) return requestAnimationFrame(tick);
    // One opaque RGB swatch per integer. Avoid changing the paint area on
    // every callback. Count all JS ticks even when paints are coalesced.
    const metrics=[ticks,end-start,first,gap,scroll,layout,body,decode];
    metrics.forEach((value,i) => {
      const n=Math.min(0xffffff,Math.round(i ? value*1000 : value));
      ink.fillStyle='#'+n.toString(16).padStart(6,'0');
      ink.fillRect(8*i,0,8,8);
    });
    ink.fillStyle='#47d1b2'; ink.fillRect(64,0,8,8);
  }
  requestAnimationFrame(tick);
}, {once:true});
</script>
"""


def app(data, name, color, count, width, height, *, probe=False):
    layout = 'heavy' if name == 'light' else name.removesuffix('-probe')
    style, script = STYLE, SCRIPT
    if probe:
        script = SCRIPT[:SCRIPT.index("addEventListener('load'")] + PROBE.replace(
            'PREDECODE', 'true' if name == 'light' else 'false')
    if name == 'light':
        style = style.replace('.heavy article{box-shadow:0 3px 14px #a6bdce}', '')
    files = {}
    text = ('Cross the footbridge and follow the river through the pine trees. '
            'After the bend, a narrow path returns to the meadow above the lake.')
    rows = []
    for i in range(count or 80):
        if not count:
            rows.append(f'<p>Section {i+1}. {text}</p>')
            continue
        filename = f'hill{i:02d}.png'
        files[filename] = picture(i, width, height)
        img = f'<img src="{filename}" width="{width}" height="{height}" alt="">'
        chart = '<canvas width="500" height="96"></canvas>' if layout == 'heavy' else ''
        rows.append(f'<article>{img}<div><b>Trail {i+1}</b><p>{text}</p>{chart}</div></article>')
    ruler = ''.join(f'<i style="background:#{0x315000+i:06x}"></i>' for i in range(242))
    title = f'Trail notes {layout}'
    files['index.html'] = (f'<!doctype html><meta charset=utf-8><title>{title}</title>{style}'
                           f'<header style="background:#{color}"><span id=ready></span>{title}</header>'
                           f'<main class="{layout}">{"".join(rows)}</main><aside>{ruler}</aside>{script}').encode()
    size = package(data, name, title, files)
    print(name, size, 'bytes', count, 'pictures', width, height)


def package(data, name, title, files):
    folder = data / 'lumo-extras/web-apps' / name
    folder.mkdir()
    names, payload = [], bytearray()
    for asset, raw in sorted(files.items()):
        put(folder / 'assets' / asset, raw)
        names.append([asset, len(raw), False, digest(raw)])
        payload.extend(raw)
    header = json.dumps(dict(format=1, id=name, title=title, online=False, files=names),
                        separators=(',', ':')).encode()
    put(folder / 'receipt', header)
    put(folder / 'title', title.encode())
    put(folder / 'digest', digest(header + b'\n' + payload).encode())
    return len(payload)


def pressure(data):
    # Use only in a disposable tab with the supervisor's kernel hard cap.
    # Keep allocating until the supervisor stops the tab or Up releases it.
    ruler = ''.join(f'<i style="background:#{0x315000+i:06x}"></i>' for i in range(242))
    page = '<!doctype html><meta charset=utf-8><title>Memory check</title>' + STYLE + f'<aside>{ruler}</aside>' + """
<header style="background:#653580"><span id=ready></span>Memory check</header>
<main><p id=result>Down starts the check. Up releases the buffers.</p></main>
<script>
const label=document.querySelector('#result'), marker=document.querySelector('#ready');
const buffers=[];
let timer, started=false, bounded=false;
marker.style.background='#5a0000';
function release() {
  clearTimeout(timer);
  buffers.length=0;
  label.textContent='Buffer references released.';
  marker.style.background='#5affff';
}
function next() {
  const slab=new Uint8Array(4*1024*1024);
  for (let p=0;p<slab.length;p+=4096) slab[p]=1;
  buffers.push(slab);
  const mib=buffers.length*4;
  label.textContent=mib+' MiB held. Up releases the buffers.';
  // The ARM fixture needs 192 MiB RSS before the final 16 MiB step.
  // Hold the allocation below the 224 MiB stop while the driver scrolls.
  if (bounded && mib===168) {
    marker.style.background='#439d76';
    return;
  }
  marker.style.background='#'+(0x5a0000+mib).toString(16);
  timer=setTimeout(next,100);
}
addEventListener('keydown',e=>{
  if (e.key==='ArrowUp') release();
  if (e.key==='ArrowRight' && !started && !e.repeat) {
    // One synchronous burst, only under the disposable guest tab's hard cap.
    started=true;
    for (let i=0;i<80;i++) {
      const slab=new Uint8Array(1024*1024);
      for (let p=0;p<slab.length;p+=4096) slab[p]=1;
      buffers.push(slab);
    }
    return;
  }
  if ((e.key==='ArrowDown' || e.key==='ArrowLeft') && !started && !e.repeat) {
    bounded=e.key==='ArrowLeft';
    e.preventDefault();
    started=true;
    next();
  }
});
addEventListener('pagehide',release);
</script>"""
    print('pressure', package(data, 'pressure', 'Memory check', {'index.html':page.encode()}), 'bytes')


if __name__ == '__main__':
    os.umask(0o022)
    temp = Path(os.environ['TMPDIR']).resolve()
    data = Path(sys.argv[1]).resolve()
    apps = data / 'lumo-extras/web-apps'
    if (temp.parent != Path('/var/tmp') or not temp.name.startswith('project-step.')
            or temp.stat().st_uid != os.getuid() or data != temp / 'web-data'
            or apps.resolve() != apps or not (apps / 'desk/receipt').is_file()):
        raise ValueError('Run web.py in the same project_step first')
    if sys.argv[2:] == ['--diagnostics']:
        app(data, 'plain-probe', '245993', 0, 0, 0, probe=True)
        app(data, 'medium-probe', '007960', 36, 448, 252, probe=True)
        app(data, 'heavy-probe', '9e460c', 72, 640, 360, probe=True)
        app(data, 'light', '9e460c', 72, 528, 210, probe=True)
        pressure(data)
    elif len(sys.argv) == 2:
        app(data, 'plain', '245993', 0, 0, 0)
        app(data, 'medium', '007960', 36, 448, 252)
        app(data, 'heavy', '9e460c', 72, 640, 360)
    else:
        raise ValueError('Expected a project_step web-data path and optional --diagnostics')
