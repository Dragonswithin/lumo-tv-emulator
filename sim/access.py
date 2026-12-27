# SPDX-License-Identifier: GPL-2.0-or-later
"""The private socket between an emulator window and the assistants on this PC.

A window listens on $XDG_RUNTIME_DIR/lumo-tv-emulator/PID.sock only while its
user allows AI access. Folder and socket belong to that user alone (0700 and
0600), and both ends check the user ID of the other. There is no network
listener. `Listener` is the window's end and `Link` the client's. A Link
stays with the window it joined and reports the session it last read about,
so sim/assistant.py can refuse a caller who expects another one.

Both ends exchange one JSON object per line through `Channel`, which never
blocks. A client sends hello, call and cancel. A window sends welcome,
progress, one result or error per call, and closing with a reason.

`SaveFolder` is the folder that the user granted for new files at launch.
"""

import json
import os
from pathlib import Path
import socket
import stat
import struct

from . import commands
from .commands import FAILED, NOT_READY, CommandError

NAME = "lumo-tv-emulator"
REQUEST_BYTES = 1 << 16
ANSWER_BYTES = 1 << 25  # a capture in base64 has to fit
ASK = "Ask the user to open Lumo TV Emulator and choose AI access → Read only or Read and control."


def folder(*, create=False):
    """The user's private runtime folder for these sockets."""
    root = os.environ.get("XDG_RUNTIME_DIR", "")
    if not os.path.isabs(root):
        raise OSError("AI access needs the private runtime folder of a desktop session (XDG_RUNTIME_DIR).")
    path = Path(root) / NAME
    if create:
        path.mkdir(mode=0o700, exist_ok=True)
    info = path.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise OSError(f"{path} must be a folder that only you can open.")
    return path


def same_user(sock):
    """Whether the process at the other end runs as this user."""
    size = struct.calcsize("3i")
    _, user, _ = struct.unpack("3i", sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, size))
    return user == os.getuid()


class Channel:
    """JSON objects, one per line, over a stream socket that never blocks."""

    def __init__(self, sock, longest):
        sock.setblocking(False)
        self.sock = sock
        self.longest = longest
        self.incoming = bytearray()
        self.outgoing = bytearray()
        self.open = True

    def fileno(self):
        return self.sock.fileno()

    def send(self, message):
        if self.open:
            self.outgoing += json.dumps(message).encode() + b"\n"
            self.flush()

    def flush(self):
        """Send what the other end can take now. The rest stays in outgoing.

        When the other end has left, its last words can still wait here. receive() reads them and then closes."""
        while self.open and self.outgoing:
            try:
                sent = self.sock.send(self.outgoing[:1 << 16])
            except BlockingIOError:
                return
            except OSError:
                self.outgoing.clear()
                return
            del self.outgoing[:sent]

    def receive(self):
        """Every complete message so far. A malformed or oversized line closes the channel."""
        messages = []
        while self.open:
            try:
                block = self.sock.recv(1 << 16)
            except BlockingIOError:
                break
            except OSError:
                block = b""
            if not block:
                self.close()
                break
            start = len(self.incoming)
            self.incoming += block
            while (end := self.incoming.find(b"\n", start)) >= 0:
                try:
                    message = json.loads(self.incoming[:end])
                except (ValueError, RecursionError):
                    message = None
                if not isinstance(message, dict):
                    self.close()
                    return messages
                messages.append(message)
                del self.incoming[:end + 1]
                start = 0
            if len(self.incoming) > self.longest:
                self.close()
        return messages

    def close(self):
        self.open = False
        self.outgoing.clear()
        self.sock.close()


class Listener:
    """A window's socket. It exists from here until close()."""

    def __init__(self):
        home = folder(create=True)
        for path in home.glob("*.sock"):
            # Left by a window that crashed. Never touch the socket of a live process.
            if path.stem.isdecimal() and (int(path.stem) == os.getpid() or not Path("/proc", path.stem).exists()):
                path.unlink(missing_ok=True)
        self.path = home / f"{os.getpid()}.sock"
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            self.sock.bind(str(self.path))
            # Nobody can connect before listen(), so the permissions are never late.
            self.path.chmod(0o600)
            self.sock.listen(4)
            self.sock.setblocking(False)
        except BaseException:
            self.close()
            raise

    def accept(self):
        """The next waiting client of the same user, or None."""
        while True:
            try:
                client, _ = self.sock.accept()
            except OSError:  # Nobody is waiting, or the client has left again.
                return None
            if same_user(client):
                return Channel(client, REQUEST_BYTES)
            client.close()

    def close(self):
        self.path.unlink(missing_ok=True)
        self.sock.close()


def reachable():
    """Connected sockets of the windows that allow access now, by process ID."""
    found = {}
    try:
        paths = sorted(folder().glob("*.sock"))
    except OSError:
        return found
    for path in paths:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.setblocking(False)  # A window that hangs, with a full queue, then refuses at once.
        try:
            sock.connect(str(path))
            if same_user(sock):
                found[path.stem] = sock
                continue
        except OSError:  # The window has closed and left its socket behind.
            pass
        sock.close()
    return found


class Link:
    """A client's end. With a channel it belongs to a session in this process and never joins another."""

    def __init__(self, label, *, window=None, channel=None):
        self.label = label
        self.window = str(window) if window else None
        self.channel = channel
        self.fixed = channel is not None
        self.greeted = False
        self.welcomed = False  # A window runs nothing before its welcome.
        self.session = None  # the session that the caller last read about
        self.waiting = set()
        self.reason = ""

    def _join(self):
        windows = reachable()
        chosen = self.window or (next(iter(windows)) if len(windows) == 1 else None)
        sock = windows.pop(chosen, None)
        for other in windows.values():
            other.close()
        if sock is None and self.window:
            raise CommandError(NOT_READY, f"Window {self.window} is closed or does not allow AI access. {ASK}")
        if sock is None and windows:
            raise CommandError(NOT_READY, f"{len(windows)} emulator windows allow AI access: {', '.join(windows)}. "
                                          "Ask the user to keep it on in one of them, or to start this server with "
                                          "--window and one of these process IDs.")
        if sock is None:
            raise CommandError(NOT_READY, f"No open emulator window allows AI access. {ASK}")
        self.channel, self.reason = Channel(sock, ANSWER_BYTES), ""
        self.greeted = self.welcomed = False

    def call(self, number, name, arguments, *, progress=False):
        """Send one call. CommandError when no window can take it."""
        if self.channel is None:
            self._join()
        if not self.channel.open:
            raise CommandError(NOT_READY, self.reason or "The emulator session has ended.")
        if not self.greeted:
            self.channel.send({"hello": self.label, "commands": commands.digest(), "session": self.session})
            self.greeted = True
        self.waiting.add(number)
        self.channel.send({"call": number, "name": name, "arguments": arguments, "progress": progress})

    def cancel(self, number):
        """Stop a call. Its answer is dropped if it still arrives."""
        if number in self.waiting:
            self.waiting.discard(number)
            self.channel.send({"cancel": number})

    def receive(self):
        """New answers and progress as (number, message). A lost window fails every open call."""
        if self.channel is None:
            return []
        answers = []
        for message in self.channel.receive():
            number = message.get("id")
            if "closing" in message:
                self.reason = message["closing"]
            elif "welcome" in message:
                self.welcomed = True
                self.session = self.session or message["welcome"]
            elif number in self.waiting:
                self.session = message.get("session", self.session)
                if "progress" not in message:
                    self.waiting.discard(number)
                answers.append((number, message))
        if not self.channel.open:
            code, text = NOT_READY, self.reason or "The emulator window closed."
            if self.welcomed:
                code = FAILED
                text += " This command may have had an effect, so look at the TV before you repeat it."
            answers += [(number, {"error": {"code": code, "message": text}}) for number in sorted(self.waiting)]
            self.waiting.clear()
            if not self.fixed:
                self.channel = None
        return answers

    def close(self):
        if self.channel:
            self.channel.close()


class SaveFolder:
    """The one folder for new files, granted by the user when the program started."""

    def __init__(self, path):
        self.path = Path(path).expanduser().resolve(strict=True)
        if not self.path.is_dir():
            raise ValueError("--save-folder needs an existing folder.")
        self.identity = self._identity()

    def _identity(self):
        info = self.path.lstat()
        return info.st_dev, info.st_ino

    def new(self, name, endings):
        """The path of a new file directly in this folder. Nothing outside it has a valid name."""
        if name != Path(name).name or name.startswith(".") or not name.isprintable():
            raise commands.invalid("file must be a plain name without a folder, and must not start with a dot.")
        if not name.lower().endswith(endings):
            raise commands.invalid(f"file must end in {' or '.join(endings)}.")
        try:
            moved = self._identity() != self.identity
        except OSError:
            moved = True
        if moved:
            raise CommandError(NOT_READY, "The folder that the user granted for saved files was moved or replaced.")
        target = self.path / name
        if os.path.lexists(target):
            raise commands.invalid(f"{name} exists already. Choose a new name. Existing files are never replaced.")
        return target


def write_new(path, data):
    """Create one private file. An existing file or link of that name stays as it is."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        with os.fdopen(fd, "wb") as out:
            out.write(data)
    except BaseException:
        os.unlink(path)
        raise
