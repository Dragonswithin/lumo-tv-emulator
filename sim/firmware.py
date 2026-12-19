# SPDX-License-Identifier: GPL-2.0-or-later
"""Read local image containers and identify update media without unpacking into the host."""

import contextlib
from collections import deque
from dataclasses import dataclass
import gzip
import os
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import zipfile
import zlib

from . import profile

MAX_UPDATE = 1024 * profile.MIB
MAX_DIRECTORY = profile.MIB
SELECTOR = "updatelogic.txt"


@dataclass(frozen=True)
class Image:
    format: str
    size: int
    # Only an update has a name to preserve on the guest's USB file system.
    name: str = ""
    selector: bytes = b""

    @property
    def update(self):
        return bool(self.name)

    @property
    def description(self):
        if self.update:
            return f"USB update · {self.name} · {self.size:,} bytes"
        return f"Full card · {self.format} · {self.size:,} bytes"


@contextlib.contextmanager
def readonly(path):
    """Hold the same regular file throughout the operation and check for edits."""
    before = os.lstat(path)
    if not stat.S_ISREG(before.st_mode):
        raise ValueError("Choose a regular file. Links, folders and devices cannot be used.")
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "rb", buffering=0) as source:
        opened = os.fstat(fd)
        if not os.path.samestat(before, opened) or not stat.S_ISREG(opened.st_mode):
            raise ValueError("The selected file changed while opening it.")
        yield source, opened.st_size
        final = os.fstat(fd)
        if ((final.st_size, final.st_mtime_ns, final.st_ctime_ns) !=
                (opened.st_size, opened.st_mtime_ns, opened.st_ctime_ns)):
            raise OSError("The source file changed while being copied.")


def _directory(source, size):
    """Bound the central directory before the ZIP reader allocates a member list."""
    tail = os.pread(source.fileno(), min(size, 65557), max(0, size - 65557))
    at = tail.rfind(b"PK\x05\x06")
    if at < 0 or len(tail) - at < 22:
        raise ValueError("Incomplete ZIP directory.")
    disk, start, count, total, length, offset, comment = struct.unpack_from("<4H2IH", tail, at + 4)
    end = size - len(tail) + at
    # Some writers emit a ZIP64 trailer even for a single card below 4 GiB.
    if end >= 20 and os.pread(source.fileno(), 4, end - 20) == b"PK\x06\x07":
        record = os.pread(source.fileno(), 56, end - 76) if end >= 76 else b""
        if len(record) != 56 or not record.startswith(b"PK\x06\x06"):
            raise ValueError("Unsupported ZIP64 directory.")
        disk, start, count, total, length, offset = struct.unpack_from("<2I4Q", record, 16)
    if (disk or start or count != total or total > 512 or length > MAX_DIRECTORY
            or offset + length > end or at + 22 + comment != len(tail)):
        raise ValueError("Use a single, complete ZIP with the TV files.")


def _update(model, name, size, selector):
    if model.update_format != "utv":
        raise ValueError("This TV model has no UTV update drive.")
    if not (0 < size <= MAX_UPDATE and re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._-]{0,110}\.[uU][tT][vV]", name)):
        raise ValueError("Use the original UTV filename and a package up to 1 GiB.")
    if selector is None:
        selector = name.encode("ascii")
    # Early releases also ship an empty selector. Preserve it byte for byte.
    if selector and selector.rstrip(b"\r\n") != name.encode("ascii"):
        raise ValueError("The update selector does not match the package name. Check the original ZIP.")
    return Image("UTV", size, name, selector)


def _regions(files, model):
    """Match a complete set by name, never by guessing the order of equal-sized regions."""
    if len(model.regions) < 2:
        return ()
    expected = dict(model.regions)
    members = {}
    group = None
    for entry in files:
        path = PurePosixPath(entry.filename)
        label = path.stem if path.suffix.lower() in (".img", ".raw", ".bin") else path.name
        label = label.lower()
        prefix = ""
        if device := re.fullmatch(r"(mmcblk[0-9]+)(boot0|boot1|rpmb)?", label):
            prefix = device[1]
            label = device[2] or "user"
        if label not in expected or entry.file_size == model.card_bytes:
            continue
        if group is not None and group != (path.parent, prefix):
            raise ValueError("Keep all card regions from one device together in one ZIP folder.")
        group = (path.parent, prefix)
        if label in members:
            raise ValueError(f"Choose a ZIP with just one {label} region.")
        if entry.file_size != expected[label]:
            raise ValueError(f"Expected {expected[label]:,} bytes for the {model.code} {label} region.")
        members[label] = entry
    if not members:
        return ()
    if missing := [name for name in expected if name not in members]:
        raise ValueError(f"Incomplete {model.code} card. Missing " + ", ".join(missing) + ".")
    return tuple(members[name] for name in expected)


class _CardReader:
    """Forward-only reads can span two or more adjacent ZIP members."""

    def __init__(self, streams):
        self.streams = deque(streams)

    def read(self, size=-1):
        chunks = []
        while size and self.streams:
            block = self.streams[0].read(size)
            if not block:
                self.streams.popleft()
                continue
            chunks.append(block)
            if size > 0:
                size -= len(block)
        return b"".join(chunks)


def _members(archive, model, card_size):
    files = []
    for entry in archive.infolist():
        path = PurePosixPath(entry.filename)
        if (path.is_absolute() or ".." in path.parts or "\\" in entry.filename
                or entry.orig_filename != entry.filename or stat.S_ISLNK(entry.external_attr >> 16)):
            raise ValueError("Use an archive containing only ordinary TV files.")
        if not entry.is_dir() and "__MACOSX" not in path.parts and not path.name.startswith("._"):
            files.append(entry)
    cards = [e for e in files if e.file_size == card_size and not e.filename.lower().endswith(".utv")]
    updates = [e for e in files if e.filename.lower().endswith(".utv")]
    selectors = [e for e in files if PurePosixPath(e.filename).name.lower() == SELECTOR]
    regions = _regions(files, model)
    if (len(cards) + len(updates) + bool(regions) != 1 or len(selectors) > 1
            or (selectors and not updates)):
        raise ValueError("Choose a ZIP with one full card, one complete region set or one UTV update.")
    for entry in (*cards, *updates, *selectors, *regions):
        if entry.flag_bits & 1 or entry.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            raise ValueError("Use an unencrypted ZIP with stored or deflated members.")
    if cards:
        return Image("ZIP", card_size), cards
    if regions:
        return Image("ZIP regions", card_size), regions
    entry = updates[0]
    selector = None
    if selectors:
        sel = selectors[0]
        if sel.file_size > 256 or PurePosixPath(sel.filename).parent != PurePosixPath(entry.filename).parent:
            raise ValueError("Expected the update selector beside the UTV file.")
        selector = archive.read(sel)
    return _update(model, PurePosixPath(entry.filename).name, entry.file_size, selector), updates


@contextlib.contextmanager
def open_image(path, model=profile.DEFAULT):
    """Yield metadata and a bounded source. The caller consumes and checks the full stream at boot."""
    path = Path(path)
    card_size = model.card_bytes
    with readonly(path) as (source, size), contextlib.ExitStack() as stack:
        magic = os.pread(source.fileno(), 4, 0)
        suffix = path.suffix.lower()
        reader = source
        try:
            if suffix == ".utv":
                info = _update(model, path.name, size, None)
            elif suffix == ".zip" or magic.startswith(b"PK\x03\x04"):
                _directory(source, size)
                archive = stack.enter_context(zipfile.ZipFile(source))
                info, members = _members(archive, model, card_size)
                streams = [stack.enter_context(archive.open(member)) for member in members]
                reader = streams[0] if len(streams) == 1 else _CardReader(streams)
            elif suffix == ".gz" or magic.startswith(b"\x1f\x8b\x08"):
                if (size < 18 or not magic.startswith(b"\x1f\x8b\x08")
                        or int.from_bytes(os.pread(source.fileno(), 4, size - 4), "little") != card_size % (1 << 32)):
                    raise ValueError(f"Expected a gzip copy of a {card_size:,}-byte {model.code} card.")
                info = Image("gzip", card_size)
                reader = stack.enter_context(gzip.GzipFile(fileobj=source, mode="rb"))
            elif size == card_size:
                info = Image("raw", card_size)
            elif size == dict(model.regions).get("user"):
                raise ValueError(f"This matches the {model.code} user area alone. "
                                 "Choose a complete card or a ZIP with all card regions.")
            else:
                raise ValueError(f"Expected a {card_size:,}-byte {model.code} card or a compatible update file.")
            yield info, reader
        except (zipfile.BadZipFile, gzip.BadGzipFile, zlib.error, EOFError, NotImplementedError) as exc:
            raise ValueError("Invalid or incomplete TV archive.") from exc


def inspect(path, model=profile.DEFAULT):
    """A quick layout check only. It cannot establish firmware compatibility."""
    with open_image(path, model) as (info, _):
        return info
