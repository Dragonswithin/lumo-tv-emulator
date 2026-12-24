# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the archive, the per-user installation and a visible bench in a temporary profile."""

import argparse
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
from sim import engines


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


def check(tmp, *, cpu=False):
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
    run("./install", "--with-engines", fails=True)
    assert not (menu.exists() or app.exists())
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
    # Even when the CPU build is present, copying it is opt-in. Only the
    # four named outputs and their manifest may follow the app.
    local = source / "build/engines/programs"
    local.mkdir(parents=True)
    binaries = engines.load() if cpu else {name: b"inert test" + name.encode() for name in engines.ENGINE_NAMES}
    for name, data in binaries.items():
        (local / name).write_bytes(data)
    (local / "SHA256SUMS").write_bytes(engines.checksums(binaries))
    (local / marker).touch()
    installed = app / "build/engines/programs"
    run("./install")
    assert not installed.exists()
    bad = local / "lumo-controller"
    bad.write_bytes(b"modified")
    run("./install", "--with-engines", fails=True)
    assert not installed.exists()
    bad.write_bytes(binaries[bad.name])
    run("./install", "--with-engines")
    run("./install", "--with-engines")
    assert not (installed / marker).exists() and engines.load(installed) == binaries
    (installed / bad.name).chmod(0o700)
    (installed / bad.name).write_bytes(b"changed")
    run(app / "install", "--remove", fails=True)
    assert menu.exists() and (installed / bad.name).read_bytes() == b"changed"
    (installed / bad.name).write_bytes(binaries[bad.name])
    run("./install", "--remove")
    assert not (menu.exists() or app.exists()) and bad.exists()
    run("./install", "--with-engines")
    assert engines.load(installed) == binaries
    print("PASS  Local CPU opt-in, upgrade, checksums, unexpected file and removal guards", flush=True)
    source.rename(tmp / "moved")
    run(app / "desktop/lumo-tv-emulator", "--help", cwd=tmp)
    print("PASS  Independent launcher, unrelated files, symlink and changed file checks", flush=True)
    test = ["tests.boot_check", "--folder"] if cpu else ["tests.desktop_check"]
    subprocess.run([sys.executable, "-B", "-m", *test], cwd=app, env=env, check=True, timeout=30)
    run(app / "install", "--remove", cwd=tmp)
    assert not (menu.exists() or app.exists())
    print("PASS  Preview removed from the temporary user profile")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpu", action="store_true", help="Exercise the installed app with a real local CPU build")
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as folder:
        check(Path(folder), **vars(parser.parse_args()))
