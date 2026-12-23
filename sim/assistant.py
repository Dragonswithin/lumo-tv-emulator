# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the commands of connected assistants in the window that allows them.

`Assistant` belongs to one Session of sim/launcher.py and outlives its
windows. The user's choice in the window (sim/access_menu.py) sets `level`.
While that is not "off", clients can connect through sim/access.py. poll()
serves them all and has to be called often, always from the Qt thread, as
every board and window belongs to it. Nothing here imports Qt.

The actions carry out the commands of sim/commands.py. Each is a function
that takes a `Desk` and the checked input. It returns its answer, or it
yields until the next poll while it waits. Several clients can read at the
same time, but only one command at a time can change something. A command
ends early when its client leaves, when the user limits the access or when
the TV session is replaced. Its generator is then closed, so an action puts
back what it holds, such as a pressed button, in a finally block.
"""

import base64
import inspect
import os
import sys
import time
import traceback

from . import access, commands
from .commands import BUSY, CHANGED, FAILED, FORBIDDEN, CommandError

LEVELS = ("off", "read", "control")
MAX_CLIENTS = 4
MAX_CALLS = 4  # open at the same time for one client
MAX_UNREAD = 1 << 24  # bytes of answers that one client has not taken yet
PROGRESS_SECONDS = 0.5


class Client:
    """One connection. It counts as an assistant after its hello."""

    def __init__(self, channel):
        self.channel = channel
        self.name = ""
        self.session = None  # the TV session that this client last read about


class Job:
    """One command on its way."""

    def __init__(self, client, number, command, window, report):
        self.client, self.number, self.command, self.window = client, number, command, window
        self.report = report  # whether the client asked for progress
        self.reported = self.done = 0
        self.steps = None
        self.running = self.cancelled = False


class Desk:
    """What an action works with. The window stays the one that the command started in."""

    def __init__(self, assistant, job):
        self.assistant, self.job = assistant, job
        self.window = job.window
        self.board = job.window.board
        self.session = assistant.session
        self.folder = assistant.folder
        self.level = assistant.level
        self.token = assistant.token

    @property
    def alive(self):
        """Whether this command's board still exists. A replaced or failed one has closed its files."""
        return self.session.window is self.window and not self.board.error

    def record(self, text):
        """Show the user what an assistant did, beside the board's own events."""
        self.window.inputs.record(f"AI · {text}")

    def progress(self, done, total):
        """Report a long command. Raises InterruptedError once nobody waits for it."""
        job = self.job
        if job.cancelled:
            raise InterruptedError("The assistant cancelled this command.")
        now = time.monotonic()
        if job.report and done > job.done and now - job.reported >= PROGRESS_SECONDS:
            job.reported, job.done = now, done  # MCP wants a larger number each time.
            job.client.channel.send({"id": job.number, "progress": [done, total]})


def _steps(action, desk, arguments):
    """Let plain functions and generators run the same way."""
    answer = action(desk, **arguments)
    return (yield from answer) if inspect.isgenerator(answer) else answer


class Assistant:
    def __init__(self, session, actions, *, folder=None):
        if actions.keys() != commands.COMMANDS.keys():
            raise ValueError("Every command needs exactly one action.")
        self.session = session  # its window attribute is the open window
        self.actions = actions
        self.folder = folder
        self.level = "off"
        self.listener = None
        self.private = False  # a session that one client started for itself
        self.ended = False  # that client has left
        self.clients = []
        self.jobs = []
        self.window = None
        self.count = 0

    @property
    def token(self):
        """Identify the TV session. It changes with the board, not with a cold boot."""
        if self.session.window is not self.window:
            self.window = self.session.window
            self.count += 1
        return f"{os.getpid()}-{self.count}"

    @property
    def names(self):
        return [client.name for client in self.clients if client.name]

    def allow(self, level):
        """Apply the user's choice. "off" ends every connection. OSError when no socket can be made."""
        if level not in LEVELS:
            raise ValueError("Unknown access level")
        if level == "off":
            self.close("The user turned AI access off.")
        elif self.listener is None and not self.private:
            self.listener = access.Listener()
        self.level = level

    def start_private(self, channel, level):
        """Serve the one client that started this session, with no socket for others."""
        self.private = True
        self.clients.append(Client(channel))
        self.level = level

    def close(self, reason):
        self.level = "off"
        if self.listener:
            self.listener.close()
            self.listener = None
        for client in list(self.clients):
            client.channel.send({"closing": reason})
            client.channel.close()
            self.drop(client)

    def poll(self):
        """Serve everyone once. An action that lets Qt process events can enter here again."""
        while self.listener and (channel := self.listener.accept()):
            if len(self.clients) < MAX_CLIENTS:
                self.clients.append(Client(channel))
            else:
                channel.send({"closing": f"{MAX_CLIENTS} assistants are connected already."})
                channel.close()
        for client in list(self.clients):
            for message in client.channel.receive():
                self.receive(client, message)
        for job in list(self.jobs):
            if job in self.jobs and not job.running:
                self.step(job)
        for client in list(self.clients):
            client.channel.flush()
            if not client.channel.open:
                self.drop(client)

    def receive(self, client, message):
        if "hello" in message:
            self.greet(client, message)
        elif not client.name:
            client.channel.close()
        elif "cancel" in message:
            for job in list(self.jobs):
                if job.client is client and job.number == message["cancel"]:
                    self.stop(job)
        elif "call" in message:
            self.call(client, message)

    def greet(self, client, message):
        if message.get("commands") != commands.digest():
            client.channel.send({"closing": "The window and the assistant's server come from different versions of the "
                                            "emulator. Ask the user to restart both."})
            client.channel.close()
            return
        # The window shows the name, so it stays plain text there.
        name = "".join(c for c in str(message["hello"]) if c.isprintable() and c not in "<>&").strip()
        client.name = name[:40] or "An assistant"
        client.session = message.get("session") or self.token
        client.channel.send({"welcome": self.token})

    def call(self, client, message):
        number = message["call"]
        try:
            command, arguments = commands.check(message.get("name"), message.get("arguments"))
            self.permit(client, command)
        except CommandError as error:
            self.refuse(client, number, error)
            return
        job = Job(client, number, command, self.session.window, message.get("progress") is True)
        job.steps = _steps(self.actions[command.name], Desk(self, job), arguments)
        self.jobs.append(job)
        self.step(job)

    def permit(self, client, command):
        """Refuse a call that this client may not make now."""
        if sum(job.client is client for job in self.jobs) >= MAX_CALLS:
            raise CommandError(BUSY, f"{MAX_CALLS} commands are open. Wait for their answers first.")
        if len(client.channel.outgoing) > MAX_UNREAD:
            raise CommandError(BUSY, "Earlier answers are still waiting for you. Read them first.")
        if client.session != self.token and command.name != "emulator_status":
            raise CommandError(CHANGED, "Another TV session is open since you last looked. Read emulator_status first.")
        if command.reads:
            return
        if self.level != "control":
            raise CommandError(FORBIDDEN, "This session is open for reading only. The user can allow changes in the "
                                          "emulator window under AI access → Read and control.")
        if any(not job.command.reads for job in self.jobs):
            raise CommandError(BUSY, "Another command is still changing the TV. Wait for it to finish.")

    def step(self, job):
        """Run a command up to its next wait and send its answer when it is done."""
        if job.cancelled:
            self.stop(job)
            return
        job.running = True
        try:
            if job.window is not self.session.window:
                raise CommandError(CHANGED, "The user opened another TV session while this command was running. "
                                            "Read emulator_status first.")
            if not job.command.reads and self.level != "control":
                raise CommandError(FORBIDDEN, "The user has just limited AI access to reading. "
                                              "This command may have had an effect.")
            next(job.steps)
            return
        except StopIteration as end:
            self.answer(job, end.value)
        except CommandError as error:
            self.refuse(job.client, job.number, error)
        except InterruptedError:
            pass
        except Exception:  # A mistake in one command must never stop the user's TV.
            traceback.print_exc(file=sys.stderr)
            self.refuse(job.client, job.number, CommandError(
                FAILED, "The command stopped with an unexpected error. The emulator printed the details."))
        finally:
            job.running = False
        self.stop(job)

    def stop(self, job):
        """End a command without an answer. A running one notices at its next progress report."""
        job.cancelled = True
        if job.running:
            return
        if job in self.jobs:
            self.jobs.remove(job)
        try:
            job.steps.close()
        except Exception:
            traceback.print_exc(file=sys.stderr)

    def answer(self, job, answer):
        message = {"id": job.number}
        if isinstance(answer, commands.Answer):
            message["image"], message["image_type"] = base64.b64encode(answer.image).decode(), answer.image_type
            answer = answer.values
        message["result"] = answer
        if job.command.name == "emulator_status":
            job.client.session = message["session"] = answer["session"]
        job.client.channel.send(message)

    def refuse(self, client, number, error):
        client.channel.send({"id": number, "error": {"code": error.code, "message": str(error)}})

    def drop(self, client):
        for job in list(self.jobs):
            if job.client is client:
                self.stop(job)
        if client in self.clients:
            self.clients.remove(client)
        self.ended = self.private and not self.clients
