"""Stage the local ARM WPE CPU release and a synthetic offline app for the guest only.

Use python3 -B study/web.py "$TMPDIR/web-data" and compile study/web.c as
web-data/web. Merge web-data/. into the private data tree before clean.py.
"""
import hashlib
import json
import os
from pathlib import Path
import sys
import tarfile


def digest(data):
    return hashlib.sha256(data).hexdigest()


def put(path, contents, executable=False):
    path.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
    with path.open('xb') as out:
        out.write(contents)
    path.chmod(0o755 if executable else 0o644)


def stage(release, data):
    # The CPU release has no graphics adapter or vendor GPU binary.
    index = (release / 'engine.json').read_bytes()
    if digest(index) != 'caeaf43c3c34673aeee19ea07e02ac9fb6e2f54c53efd44f75ce4e47d20f6258':
        raise ValueError('Wrong WPE receipt')
    receipt = json.loads(index)
    controller = release / 'release.tar'
    with controller.open('rb') as stream:
        if hashlib.file_digest(stream, 'sha256').hexdigest() != '7e468e825ec711889afeaea03c54327a4d8b4e79d668c048b84e90af6d1275ec':
            raise ValueError('Wrong WPE controller package')
    with tarfile.open(controller) as package:
        arm = package.extractfile('tree/bin/lumo-web').read()
    put(data / 'desk-web', arm, True)
    runtime = data / 'lumo-extras/web'
    full = hashlib.sha256()
    with (release / 'engine.bin').open('rb') as stream:
        for name, size, execute, checksum in receipt['files']:
            path = runtime / name
            if not path.resolve().is_relative_to(runtime) or name.startswith('gpu/'):
                raise ValueError(name)
            block = stream.read(size)
            if len(block) != size or digest(block) != checksum:
                raise ValueError(f'Invalid WPE asset {name}')
            full.update(block)
            put(path, block, execute)
        if stream.read(1) or full.hexdigest() != receipt['sha256']:
            raise ValueError('Wrong WPE payload')
    put(runtime / 'installed', full.hexdigest().encode())
    print('WPE', receipt['engine'], 'viewer', receipt['viewer'], 'engine bytes',
          (release / 'engine.bin').stat().st_size, 'controller bytes', len(arm))


# One top-level visit, two additional live documents. The controller keeps its
# exclusive visit lease and the probe records Lumo's outer role filters.
def page(title, color):
    rows = ''.join(f'<p>Reading list {i} · Item {i * 12 + 9}</p>' for i in range(50))
    return f"""<!doctype html><meta charset=utf-8><title>{title}</title>
    <style>body{{background:#{color};color:white;font:24px sans-serif;margin:48px}}
    iframe{{position:absolute;border:0;top:95px;width:550px;height:870px}}</style>
    <h1>{title}</h1>{rows}"""


def app(data):
    files = {
        'index.html': page('Notes', '224466') + """
        <script>
        let started = false;
        addEventListener("keydown", () => {
            if (started) return;
            started = true;
            for (const [name, left] of [["list",625],["agenda",1225]]) {
                const frame = document.createElement("iframe");
                frame.src = name + ".html";
                frame.style.left = left + "px";
                document.body.appendChild(frame);
            }
        });
        </script>""",
        'list.html': page('List', '469098'),
        'agenda.html': page('Agenda', '945940'),
    }
    folder = data / 'lumo-extras/web-apps/desk'
    names, payload = [], bytearray()
    for name, text in sorted(files.items()):
        raw = text.encode()
        put(folder / 'assets' / name, raw)
        names.append([name, len(raw), False, digest(raw)])
        payload.extend(raw)
    title = 'Reading'
    header = json.dumps(dict(format=1, id='desk', title=title, online=False, files=names),
                        separators=(',', ':')).encode()
    put(folder / 'receipt', header)
    put(folder / 'title', title.encode())
    put(folder / 'digest', digest(header + b'\n' + payload).encode())


if __name__ == '__main__':
    os.umask(0o022)
    temp = Path(os.environ['TMPDIR']).resolve()
    data = Path(sys.argv[1]).resolve()
    if temp.parent != Path('/var/tmp') or not temp.name.startswith('project-step.') or data != temp / 'web-data':
        raise ValueError('Expected a new project_step web-data directory')
    data.mkdir()
    (data / 'web-metrics').mkdir()
    release = Path(os.environ.get('LUMO_WEB_CPU_RELEASE',
                   Path.home() / '.local/share/lumo-tv/releases/hub-web-32f8c3d1eacd'))
    stage(release, data)
    app(data)
