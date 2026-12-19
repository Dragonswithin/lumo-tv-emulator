# SPDX-License-Identifier: GPL-2.0-or-later
"""Build a new set of CPU engines before replacing a verified local build."""
import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from . import engines, profile

RECORD = "BUILD_ID"
FILES = {*engines.ENGINE_NAMES, "SHA256SUMS"}
LEGACY_FILES = {*engines.LEGACY_NAMES, "SHA256SUMS"}


def inputs(root):
    """Fingerprint inputs copied into the CPU build, independent of checkout location."""
    digest = hashlib.sha256()
    paths = [root / "tools" / name for name in ("build-engines.sh", "engines.sha256")]
    for pattern in ("lumo-*.c", "lumo-*.h", "lumo.mak", "sx7*.patch"):
        paths.extend(sorted((root / "hardware").glob(pattern)))
    paths.extend(root / "native" / name for name in ("router.c", "router-policy.h"))
    for path in paths:
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"Expected a regular build input at {path}")
        digest.update(os.fsencode(path.relative_to(root)) + b"\0")
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def inspect(folder):
    """Only accept the known build layout, including older builds without a record
    or without the network uplink. Either kind is replaced by the next build."""
    if folder.is_symlink():
        raise ValueError("The CPU build folder cannot be a link.")
    if not folder.exists():
        return None
    contents = {p.name for p in folder.iterdir()}
    programs = folder / "programs"
    if contents - {RECORD} != {"programs"} or programs.is_symlink():
        raise ValueError("Unexpected files in the CPU build. Move that folder aside before rebuilding.")
    present = {p.name for p in programs.iterdir()}
    if present not in (FILES, LEGACY_FILES):
        raise ValueError("Unexpected files in the CPU build. Move that folder aside before rebuilding.")
    names = engines.ENGINE_NAMES if present == FILES else engines.LEGACY_NAMES
    output = hashlib.sha256(engines.checksums(engines.load(programs, names), names)).hexdigest()
    source = None
    if RECORD in contents:
        record = folder / RECORD
        if record.is_symlink() or not record.is_file() or record.stat().st_size != 130:
            raise ValueError("Expected an ordinary CPU build record.")
        raw = record.read_bytes()
        if not re.fullmatch(rb"[0-9a-f]{64} " + output.encode() + rb"\n", raw):
            raise ValueError("The CPU build record has changed. Move that folder aside before rebuilding.")
        source = raw[:64].decode("ascii")
    return source, output


@contextmanager
def lock(parent):
    fd = os.open(parent, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise ValueError("A CPU engine build is already running.") from exc
        yield
    finally:
        os.close(fd)


def publish(stage, target, previous):
    if inspect(target) != previous:
        raise ValueError("The CPU build changed during compilation. Existing files were left alone.")
    if previous is None:
        subprocess.run(["mv", "-T", "-n", "--", stage, target], check=True)
        if stage.exists():
            raise ValueError("A CPU build appeared during compilation.")
        return
    exchange = ["mv", "-T", "--exchange", "--no-copy", "--", stage, target]
    subprocess.run(exchange, check=True)
    try:
        if inspect(stage) != previous:
            raise ValueError("The previous build changed during replacement.")
    except BaseException:
        subprocess.run(exchange, check=True)
        raise


def compile_engines(root, sources, stage):
    subprocess.run([root / "tools/build-engines.sh", sources, stage], check=True)


def build(root, *, sources=None, force=False):
    parent = root / "build"
    parent.mkdir(exist_ok=True)
    target = parent / "engines"
    with lock(parent):
        expected = inputs(root)
        previous = inspect(target)
        if previous and previous[0] == expected and not force:
            print("CPU engines verified and up to date.")
            return False
        # The shell builder keeps SDKs and intermediate files in /var/tmp.
        # Only the finished programs need to be on the target filesystem.
        work = Path(tempfile.mkdtemp(dir=parent, prefix=".lumo-build."))
        stage = work / "engines"
        publishing = False
        try:
            compile_engines(root, sources or root / "sources", stage)
            if inputs(root) != expected:
                raise ValueError("Hardware sources changed during compilation. Run make engines again.")
            generated = inspect(stage)
            if not generated or generated[0]:
                raise ValueError("The compiler did not produce a fresh set of CPU engines.")
            (stage / RECORD).write_text(f"{expected} {generated[1]}\n", encoding="ascii")
            publishing = True
            publish(stage, target, previous)
        finally:
            # Do not recursively remove an unexpected file, even if someone
            # changed the previous build at the instant of the exchange.
            if publishing and stage.exists() and inspect(stage) not in (previous, (expected, generated[1])):
                raise ValueError(f"Unexpected build contents retained in {stage}")
            shutil.rmtree(work)
        print(f"CPU engines ready in {target / 'programs'}")
        return True


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--force", action="store_true", help="Recompile even with unchanged hardware sources")
    parser.add_argument("--sources", type=Path, help="Directory of the three pinned upstream archives")
    args = parser.parse_args()
    try:
        build(profile.PROJECT, **vars(args))
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"CPU build failed. {exc}", file=sys.stderr)
        sys.exit(1)
