# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the archive, the per-user installation and a visible bench in a temporary profile."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

from tools.preview import ROOT, MANIFEST, git
from tools.shortcut import APP_ID, shortcut


def unpack(directory):
    revision = git("rev-parse", "HEAD").decode().strip()
    base = f"lumo-tv-emulator-preview-{revision[:12]}-linux-x86_64"
    archive = ROOT / "build/preview" / (base + ".tar.gz")
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    assert archive.with_suffix(".gz.sha256").read_text() == f"{digest}  {archive.name}\n"
    files = set(git("ls-tree", "-r", "--name-only", revision).decode().splitlines())
    expect = files | {MANIFEST, "REVISION", "build/bench.so"}
    with tarfile.open(archive) as bundle:
        names = bundle.getnames()
        assert len(names) == len(expect) and set(names) == {base + "/" + name for name in expect}
        for member in bundle:
            assert member.isfile() and ".." not in Path(member.name).parts
            assert not member.uname and not member.gname
            path = directory / member.name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(bundle.extractfile(member).read())
            path.chmod(member.mode)
    source = directory / base
    assert (source / "REVISION").read_text().strip() == revision
    for file in files:
        assert (source / file).read_bytes() == (ROOT / file).read_bytes(), file
    print("PASS  Archive matches public source plus the bench, revision and checksums", flush=True)
    return source


def check(tmp):
    source = unpack(tmp)
    data = tmp / "user data"
    env = dict(os.environ, XDG_DATA_HOME=str(data), XDG_CONFIG_HOME=str(tmp / "settings"),
               XDG_CACHE_HOME=str(tmp / "cache"))
    env.pop("PYTHONPATH", None)
    menu = data / "applications" / (APP_ID + ".desktop")
    app = data / APP_ID

    def run(*args, cwd=source, fails=False):
        proc = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True, timeout=20)
        assert proc.returncode == (2 if fails else 0), (args, proc.stderr)

    marker = "extra-file"
    (source / marker).touch()
    menu.parent.mkdir(parents=True)
    menu.write_text("existing")
    run("./install", fails=True)
    assert not app.exists() and menu.read_text() == "existing"
    menu.unlink()
    library = source / "build/bench.so"
    library.rename(source / "saved")
    library.symlink_to(source / "saved")
    run("./install", fails=True)
    assert not (menu.exists() or app.exists())
    library.unlink()
    (source / "saved").rename(library)
    run("./install")
    run("./install")
    assert menu.is_file() and not (app / marker).exists()
    assert menu.read_text() == shortcut(app)
    assert "Actions=Firmware;" in menu.read_text() and '" --firmware' in menu.read_text()
    menu.write_text(shortcut(app, legacy=True))
    run("./install")
    assert menu.read_text() == shortcut(app)
    if validator := shutil.which("desktop-file-validate"):
        run(validator, menu)
    (app / marker).touch()
    run("./install", "--remove", fails=True)
    assert menu.is_file() and (app / marker).is_file()
    (app / marker).unlink()
    logo = app / "sim/sx7a_icon.svg"
    original = logo.read_bytes()
    logo.write_bytes(b"changed")
    run("./install", "--remove", fails=True)
    assert menu.is_file() and logo.read_bytes() == b"changed"
    logo.write_bytes(original)
    source.rename(tmp / "moved")
    run(app / "desktop/lumo-tv-emulator", "--help", cwd=tmp)
    print("PASS  Independent launcher, unrelated files, symlink and changed file checks", flush=True)
    subprocess.run([sys.executable, "-B", "-m", "tests.desktop_check"], cwd=app, env=env,
                   check=True, timeout=25)
    run(app / "install", "--remove", cwd=tmp)
    assert not (menu.exists() or app.exists())
    print("PASS  Preview removed from the temporary user profile")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as folder:
        check(Path(folder))
