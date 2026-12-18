#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Build a portable Linux hardware bench from the committed public tree."""

import gzip
import hashlib
import io
import os
from pathlib import Path
import platform
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = "PREVIEW.sha256"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def source(work, revision):
    """Follow the repository's source allowlist. Never walk build outputs or private media."""
    if git("ls-files", "-ci", "--exclude-per-directory=.gitignore", "-z"):
        raise ValueError("Tracked paths outside the public source list")
    result = {}
    for record in git("ls-tree", "-rz", revision).split(b"\0"):
        if not record:
            continue
        metadata, name = record.decode("ascii").split("\t", 1)
        mode, kind, blob = metadata.split()
        if kind != "blob" or mode not in ("100644", "100755"):
            raise ValueError("Preview sources must be regular files")
        if name.split("/")[0] in ("build", "sources", ".git") or name in (MANIFEST, "REVISION"):
            raise ValueError("Unexpected output in the source tree")
        path = work / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(git("cat-file", "blob", blob))
        result[name] = int(mode[-3:], 8)
        path.chmod(result[name])
    return result


def package(work, output, revision, stamp):
    modes = source(work, revision)
    # The regular bench recipe is the only native build in the preview.
    # Keep host-specific compiler settings and installed engines out of it.
    env = dict(PATH="/usr/bin:/bin", LC_ALL="C", HOME=str(work), TMPDIR=str(work),
               SOURCE_DATE_EPOCH=str(stamp), CFLAGS="-O2 -march=x86-64 -mtune=generic")
    subprocess.run(["make", "-s", "bench"], cwd=work, env=env, check=True)
    modes["build/bench.so"] = 0o644
    (work / "REVISION").write_text(revision + "\n", encoding="ascii")
    modes["REVISION"] = 0o644
    contents = {name: (work / name).read_bytes() for name in sorted(modes)}
    contents[MANIFEST] = "".join(f"{digest(data)}  {name}\n" for name, data in contents.items()).encode()
    modes[MANIFEST] = 0o644
    base = f"lumo-tv-emulator-preview-{revision[:12]}-linux-x86_64"
    filename = base + ".tar.gz"
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as stream:
        with tarfile.open(fileobj=stream, mode="w|", format=tarfile.GNU_FORMAT) as archive:
            for name, data in contents.items():
                item = tarfile.TarInfo(f"{base}/{name}")
                item.mode, item.mtime, item.size = modes[name], stamp, len(data)
                archive.addfile(item, io.BytesIO(data))
    blob = buf.getvalue()
    parts = {filename: blob, filename + ".sha256": f"{digest(blob)}  {filename}\n".encode()}
    output.mkdir(parents=True, exist_ok=True)
    for name, data in parts.items():
        dst = output / name
        if dst.is_symlink() or (dst.exists() and (not dst.is_file() or dst.read_bytes() != data)):
            raise ValueError(f"Different output already present at {dst}")
    for name, data in parts.items():
        if not (output / name).exists():
            with tempfile.NamedTemporaryFile(dir=output) as tmp:
                tmp.write(data)
                tmp.flush()
                os.link(tmp.name, output / name)
    print(f"Hardware preview ready in {output}\n{parts[filename + '.sha256'].decode().strip()}")


def main():
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise SystemExit("Build the preview on x86-64 Linux")
    if Path(os.fsdecode(git("rev-parse", "--show-toplevel").strip())) != ROOT:
        raise SystemExit("Build inside a clone of the public emulator repository")
    if git("status", "--porcelain", "--untracked-files=no"):
        raise SystemExit("Commit or set aside tracked changes before packaging")
    revision, stamp = git("show", "-s", "--format=%H %ct", "HEAD").decode().split()
    with tempfile.TemporaryDirectory(dir="/var/tmp", prefix="lumo-tv.") as tmp:
        package(Path(tmp), ROOT / "build" / "preview", revision, int(stamp))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"Preview build failed. {exc}") from exc
