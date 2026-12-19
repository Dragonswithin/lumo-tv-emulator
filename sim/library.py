# SPDX-License-Identifier: GPL-2.0-or-later
"""Per-model references to user files. Saving and forgetting never edit the images."""

from dataclasses import asdict, dataclass
import fcntl
import json
import os
from pathlib import Path
import tempfile

from . import firmware


@dataclass(frozen=True)
class Entry:
    name: str
    path: str
    update: bool

    def __post_init__(self):
        if (not isinstance(self.name, str) or not self.name.isprintable()
                or not self.name.strip() or len(self.name) > 72):
            raise ValueError("Choose a name with 1 to 72 printable characters.")
        if (not isinstance(self.path, str) or not self.path.isprintable() or len(self.path) > 4096
                or not Path(self.path).is_absolute() or type(self.update) is not bool):
            raise ValueError("Invalid saved firmware location.")


class Library:
    def __init__(self, model, root=None):
        self.model = model
        if root is None:
            config = Path(os.environ.get("XDG_CONFIG_HOME", ""))
            root = config if config.is_absolute() else Path.home() / ".config"
        self.path = root / "LumoTV" / "firmware" / (model.code + ".json")

    def entries(self):
        try:
            with firmware.readonly(self.path) as (source, size):
                if size > 1024 * 1024:
                    raise ValueError("The firmware library is too large.")
                saved = json.loads(source.read().decode("utf-8"))
        except FileNotFoundError:
            return []
        except (UnicodeError, json.JSONDecodeError, RecursionError) as exc:
            raise ValueError("Cannot read the firmware library. Saved entries are unchanged.") from exc
        if (not isinstance(saved, dict) or saved.get("version") != 1 or saved.get("model") != self.model.code
                or not isinstance(saved.get("files"), list) or len(saved["files"]) > 128):
            raise ValueError("Unrecognized firmware library. Saved entries are unchanged.")
        try:
            return [Entry(**item) for item in saved["files"]]
        except TypeError as exc:
            raise ValueError("Invalid library entry. Saved entries are unchanged.") from exc

    def remember(self, name, path, *, update):
        path = Path(path).expanduser().absolute()
        item = Entry(name.strip(), str(path), update)
        if firmware.inspect(path, self.model).update != update:
            raise ValueError("Choose the file in the matching card or update field.")
        self._edit(item.path, item)

    def locate(self, previous, path):
        """Move one reference without editing either file or replacing another entry."""
        path = Path(path).expanduser().absolute()
        if firmware.inspect(path, self.model).update != previous.update:
            raise ValueError("Select the same kind of file as the original.")
        item = Entry(previous.name, str(path), previous.update)
        self._edit(previous.path, item, previous=previous)
        return item

    def forget(self, path):
        self._edit(str(path), None)

    def _edit(self, key, item, *, previous=None):
        directory = self.path.parent
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        fd = os.open(directory, os.O_DIRECTORY | os.O_RDONLY | os.O_NOFOLLOW)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            entries = self.entries()
            if previous is not None and previous not in entries:
                raise ValueError("This entry changed. Reopen the library to see its latest location.")
            entries = [entry for entry in entries if entry.path != key]
            if item is not None:
                if any(e.path == item.path for e in entries):
                    raise ValueError("This file is already in the library. Choose a different file.")
                if len(entries) >= 128:
                    raise ValueError("Forget an unused file before adding another.")
                if any(e.name.casefold() == item.name.casefold() and e.update == item.update for e in entries):
                    raise ValueError("This name is in use. Choose a different name.")
                entries.append(item)
            entries.sort(key=lambda e: e.name.casefold())
            data = dict(version=1, model=self.model.code, files=[asdict(e) for e in entries])
            encoded = json.dumps(data, ensure_ascii=False, indent=2).encode("utf-8") + b"\n"
            if len(encoded) > 1024 * 1024:
                raise ValueError("The firmware library is full.")
            with tempfile.NamedTemporaryFile(dir=directory, delete=False) as temp:
                try:
                    temp.write(encoded)
                    temp.flush()
                    os.fsync(temp.fileno())
                    os.replace(temp.name, self.path)
                finally:
                    Path(temp.name).unlink(missing_ok=True)
        finally:
            os.close(fd)
