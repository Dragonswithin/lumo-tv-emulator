# SPDX-License-Identifier: GPL-2.0-or-later
"""The card that explains how to connect an assistant.

It shows this app's own command, settings to copy, what an assistant can and
cannot do, and a test. The test starts the command as an assistant's client
would, asks for the tools and for emulator_status, and ends it again. The
emulator never edits a client's settings.
"""

import json
import os
import shlex

from PySide6.QtCore import QProcess, QTimer
from PySide6.QtWidgets import QApplication, QDialog, QLineEdit

from . import commands, profile
from .mcp_server import SESSIONS
from .sx7a_widgets import button, label, layout, restyle

PROGRAM = profile.PROJECT / "desktop" / "lumo-tv-emulator"
NAME = "lumo-tv-emulator"
TEST_MS = 10_000
CAN = ("Read only: the TV's state, board readings and its picture, which can show anything that the TV shows. "
       "Read and control adds the remote, TV buttons, cables, test patterns, USB, light, standby and cold boot. "
       "Saving works only in the folder given with --save-folder.")
CANNOT = ("It cannot open firmware, choose the network, end your session or replace a file, and it never reaches a "
          "physical TV. Your choice stays for later starts until you change it.")


def shell_command():
    return shlex.join(["claude", "mcp", "add", "--scope", "user", NAME, "--", str(PROGRAM), "mcp"])


def settings():
    return json.dumps({"mcpServers": {NAME: {"command": str(PROGRAM), "args": ["mcp"]}}})


class SetupCard(QDialog):
    def __init__(self, parent, level):
        super().__init__(parent)
        self.setObjectName("files")
        self.setWindowTitle("Connect an assistant")
        self.setMinimumWidth(620)
        box = layout(self, margins=(22, 18, 22, 18), gap=10)
        for title, text in (("Claude Code · run once in a terminal, then start a new session", shell_command()),
                            ("Other clients · JSON settings", settings())):
            box.addWidget(label(title, "section"))
            row = layout(None, True, gap=8)
            line = QLineEdit(text)
            line.setReadOnly(True)
            line.setAccessibleName(title)
            line.setCursorPosition(0)
            copy = button("Copy")
            copy.clicked.connect(lambda _, text=text, copy=copy: self.copy(copy, text))
            row.addWidget(line, 1)
            row.addWidget(copy)
            box.addLayout(row)
        for title, text in (("What it can do", CAN), ("What it cannot do", CANNOT)):
            box.addWidget(label(title, "section"))
            note = label(text, "muted")
            note.setWordWrap(True)
            box.addWidget(note)
        row = layout(None, True, gap=10)
        self.test = button("Test connection")
        self.test.clicked.connect(self.start_test)
        self.result = label("" if level != "off" else "Choose Read only or Read and control before you test.", "status")
        self.result.setWordWrap(True)
        close = button("Close")
        close.clicked.connect(self.accept)
        row.addWidget(self.test)
        row.addWidget(self.result, 1)
        row.addWidget(close)
        box.addSpacing(4)
        box.addLayout(row)
        self.process = None
        self.answers = b""
        self.timeout = QTimer(self, singleShot=True, interval=TEST_MS)
        self.timeout.timeout.connect(lambda: self.finish("The command did not answer in time.", True))
        self.finished.connect(lambda: self.stop())

    @staticmethod
    def copy(sender, text):
        QApplication.clipboard().setText(text)
        sender.setText("Copied")

    def start_test(self):
        """Run the command as a client would, against this very window."""
        self.stop()
        self.test.setEnabled(False)
        self.result.setText("Testing…")
        restyle(self.result, "warning", False)
        self.answers = b""
        process = self.process = QProcess(self)
        process.readyReadStandardOutput.connect(self.read)
        process.errorOccurred.connect(lambda _: self.finish("The command could not be started.", True))
        process.start(str(PROGRAM), ["mcp", "--window", str(os.getpid())])
        for message in ({"id": 1, "method": "initialize", "params": {
                            "protocolVersion": SESSIONS[0], "capabilities": {},
                            "clientInfo": {"name": "Connection test", "version": "1"}}},
                        {"method": "notifications/initialized"},
                        {"id": 2, "method": "tools/list"},
                        {"id": 3, "method": "tools/call", "params": {"name": "emulator_status", "arguments": {}}}):
            process.write(json.dumps({"jsonrpc": "2.0", **message}).encode() + b"\n")
        self.timeout.start()

    def read(self):
        self.answers += bytes(self.process.readAllStandardOutput())
        if self.answers.count(b"\n") < 3:
            return
        try:
            _, tools, status = (json.loads(line)["result"] for line in self.answers.splitlines()[:3])
            count, refused = len(tools["tools"]), status.get("isError")
            text = status["content"][0]["text"]
        except (KeyError, TypeError, ValueError):
            self.finish("The command gave an unexpected answer.", True)
            return
        if count != len(commands.COMMANDS):
            self.finish("The command belongs to another version of the emulator.", True)
        else:
            self.finish(text if refused else f"Connected. {count} tools are ready, and the TV answered.", refused)

    def finish(self, text, warning):
        if self.process is None:
            return
        self.stop()
        self.result.setText(text)
        restyle(self.result, "warning", bool(warning))
        self.test.setEnabled(True)

    def stop(self):
        """End the test's process. Closing its input is how a client says goodbye."""
        self.timeout.stop()
        process, self.process = self.process, None
        if process is None:
            return
        process.blockSignals(True)
        process.closeWriteChannel()
        if not process.waitForFinished(1000):
            process.kill()
            process.waitForFinished(1000)
        process.deleteLater()
