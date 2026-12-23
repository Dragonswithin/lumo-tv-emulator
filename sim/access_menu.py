# SPDX-License-Identifier: GPL-2.0-or-later
"""The user's switch for AI access, and what the window shows about it.

`AccessControl` belongs to the Session of sim/launcher.py. It owns the
Assistant of sim/assistant.py and polls it from a timer in the Qt thread, so
connections survive a change of the TV model or of the card. `AccessButton`
is its face in the header of each window. Access is off until the user turns
it on, and nothing but this menu can turn it on or widen it. The last choice
is kept with the other settings of this app, and restore() takes it up when
the app starts with a window. A session that a client started for itself
neither reads nor changes it. The setup card for a new assistant is in
sim/access_setup.py.
"""

from PySide6.QtCore import QObject, QSettings, QSize, Qt, QTimer, Signal
from PySide6.QtGui import QActionGroup
from PySide6.QtWidgets import QApplication, QMenu, QMessageBox, QPushButton

from . import command_changes, command_reads
from .access_setup import SetupCard
from .assistant import Assistant
from .sx7a_widgets import DIM, MINT, icon, restyle

LEVELS = {"off": "Off", "read": "Read only", "control": "Read and control"}
CHOICE = "assistant/access"
ACTIVE_MS = 15
IDLE_MS = 200


def settings():
    return QSettings("LumoTV", "EmulatorPublic")


def kept():
    """The level that the user chose last. Off if none or nothing valid is kept."""
    try:
        level = settings().value(CHOICE, "off", type=str)
    except TypeError:  # an edited file can hold a list
        return "off"
    return level if level in LEVELS else "off"


def keep(level):
    """Keep the user's choice for the next start. False if it could not be saved."""
    config = settings()
    config.setValue(CHOICE, level)
    config.sync()
    return config.status() == QSettings.NoError


class AccessControl(QObject):
    """One switch per Session. Its buttons follow `changed`."""

    changed = Signal()

    def __init__(self, session, folder=None):
        super().__init__()
        self.session = session
        self.assistant = Assistant(session, {**command_reads.ACTIONS, **command_changes.ACTIONS}, folder=folder)
        self.timer = QTimer(self, singleShot=True, interval=IDLE_MS)
        self.timer.timeout.connect(self.poll)
        self.shown = None

    def button(self):
        return AccessButton(self)

    def restore(self):
        """Allow again what the user chose last. For a window that the user opened."""
        if (level := kept()) != "off":
            self.choose(level)

    def choose(self, level):
        try:
            self.assistant.allow(level)
        except OSError as exc:
            QMessageBox.warning(self.session.window, "AI access unavailable", str(exc))
        else:
            if not keep(level):
                QMessageBox.warning(self.session.window, "AI access not saved",
                                    "Your choice applies until this window closes. It could not be saved for the "
                                    "next start, which uses the last saved choice.")
        self.shown = None  # Redraw even if nothing changed, as the menu has already moved its mark.
        self.follow()

    def start_private(self, channel, level):
        """Serve the client that started this session for itself. The app ends when it leaves."""
        self.assistant.start_private(channel, level)
        self.follow()

    def poll(self):
        # Start again first. Qt does not repeat a timer inside its own slot,
        # and while a command saves a card its client can still cancel it.
        self.timer.start()
        self.assistant.poll()
        if self.assistant.ended:
            QApplication.quit()
        self.follow()

    def follow(self):
        """Match the timer and the buttons to the assistant's state."""
        assistant = self.assistant
        if assistant.level == "off":
            self.timer.stop()
        else:
            interval = ACTIVE_MS if assistant.clients else IDLE_MS
            if not self.timer.isActive() or self.timer.interval() != interval:
                self.timer.start(interval)
        state = assistant.level, tuple(assistant.names)
        if state != self.shown:
            self.shown = state
            self.changed.emit()

    def close(self):
        self.timer.stop()
        self.assistant.close("The emulator window closed.")


class AccessButton(QPushButton):
    """Shows whether AI access is on and who is connected, and opens the menu."""

    def __init__(self, control):
        super().__init__()
        self.control = control
        self.setObjectName("access")
        self.setAccessibleName("AI access")
        self.setCursor(Qt.PointingHandCursor)
        self.setIconSize(QSize(18, 18))
        self.short = False
        menu = QMenu(self)
        group = QActionGroup(self)
        self.levels = {}
        for level, title in LEVELS.items():
            action = self.levels[level] = menu.addAction(title)
            action.setCheckable(True)
            group.addAction(action)
            action.triggered.connect(lambda _, level=level: control.choose(level))
        menu.addSeparator()
        self.people = menu.addAction("")
        self.people.setEnabled(False)
        folder = control.assistant.folder
        saves = menu.addAction(f"Saves files only in “{folder.path.name}”" if folder else "Cannot save files")
        saves.setToolTip("Granted at launch with --save-folder")
        saves.setEnabled(False)
        menu.addSeparator()
        self.setup = menu.addAction("Connect an assistant…")
        self.setup.triggered.connect(self.show_setup)
        self.setMenu(menu)
        control.changed.connect(self.refresh)
        self.refresh()

    def compact(self, short):
        """Show the icon alone where the header has no room for words."""
        if self.short != short:
            self.short = short
            restyle(self, "short", short)
            self.refresh()

    def refresh(self):
        assistant = self.control.assistant
        names = assistant.names
        on = assistant.level != "off"
        self.levels[assistant.level].setChecked(True)
        self.setText("" if self.short else "AI connected" if names else "AI on" if on else "AI access")
        self.setIcon(icon("assistant", MINT if on else DIM))
        may = "read and control this TV" if assistant.level == "control" else "read what this TV does"
        who = ", ".join(names)
        self.people.setText(f"{who} connected" if names else "No assistant connected")
        self.setToolTip(f"{who} can {may}." if names else f"An assistant on this PC can connect and {may}." if on else
                        "Let an AI assistant on this PC use the emulator. Off until you turn it on. "
                        "Your choice is kept for the next start.")
        restyle(self, "on", on)
        restyle(self, "connected", bool(names))

    def show_setup(self):
        card = SetupCard(self.window(), self.control.assistant.level)
        try:
            card.exec()
        finally:
            card.deleteLater()
