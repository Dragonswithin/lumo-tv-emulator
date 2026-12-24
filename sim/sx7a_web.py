# SPDX-License-Identifier: GPL-2.0-or-later
"""Local Lumo Remote panel for the active virtual TV."""

from collections import deque
import json
from pathlib import Path
import time

from PySide6.QtCore import QFile, QIODevice, QObject, QSettings, Qt, Signal, Slot
from PySide6.QtGui import QColor
from PySide6.QtWebChannel import QWebChannel
from PySide6.QtWebEngineCore import QWebEnginePage, QWebEngineProfile, QWebEngineSettings
from PySide6.QtWebEngineWidgets import QWebEngineView

from . import sx7a_handset as handset, sx7a_remote

BUTTON = {value: name for name, value in sx7a_remote.COMMANDS.items()}
MAX_TEXT = 200


class Bridge(QObject):
    """No host URLs, files, guest memory writes or LAN control in the page API."""

    changed = Signal(str)
    pressed = Signal(str)
    notice = Signal(str)

    def __init__(self, parent, model, *, demo=False):
        super().__init__(parent)
        self.model = model
        self.demo = demo
        self.wake_buttons = ("power",) if demo else sx7a_remote.WAKE_BUTTONS
        self.preferences_key = f"remote/{model.code}"
        self.remote = self.pulse = None
        self.state = {}
        self.data = {}
        self.speed = 1
        self.wake = False
        self.power_after = 0
        self.standby_until = 0
        self.departing = None
        self.text = deque()
        self.input = ""
        self.show_status(None, "Offline")

    @Slot(result=str)
    def setup(self):
        config = QSettings("LumoTV", "EmulatorPublic")
        try:
            prefs = handset.preferences(config.value(self.preferences_key, "", type=str))
        except (TypeError, ValueError, RecursionError):
            prefs = handset.DEFAULTS
        return json.dumps(dict(model=self.model.code, inputs=handset.INPUTS, apps=handset.APPS,
                               demo=self.demo, wakeButtons=self.wake_buttons,
                               prefs=prefs, defaults=handset.DEFAULTS, maxText=MAX_TEXT))

    @Slot(str, result=bool)
    def save(self, raw):
        try:
            prefs = handset.preferences(raw)
        except (ValueError, RecursionError):
            return False
        config = QSettings("LumoTV", "EmulatorPublic")
        config.setValue(self.preferences_key, json.dumps(prefs))
        config.sync()
        return config.status() == QSettings.NoError

    @Slot()
    def sync(self):
        self.changed.emit(json.dumps(self.state))

    @Slot()
    def cancel(self):
        self.text.clear()

    @Slot(str, result=bool)
    def key(self, name, hold=False):
        if not self.remote or (self.wake and name not in self.wake_buttons):
            return False
        if name == "power" and (self.remote.queue or time.monotonic() < self.power_after):
            return False
        if name in ("forward", "rewind") and self.remote.queue:
            return False
        if not self.remote.submit(name, hold):
            return False
        self.cancel()
        if name in ("power", "link"):
            self.power_after = time.monotonic() + 2 * self.speed
        return True

    @Slot(str, result=bool)
    def edit(self, text):
        if (not self.remote or not self.remote.ready or not text
                or len(text) + len(self.text) > MAX_TEXT):
            return False
        try:
            keys = ["backspace" if c == "\b" else sx7a_remote.CHARACTERS[c] for c in text]
        except KeyError:
            return False
        self.text.extend(keys)
        return True

    def type_next(self):
        if self.remote.submit(self.text[0]):
            self.text.popleft()

    def show_status(self, remote, status, *, data=None, speed=1, wake=False, detail=""):
        if remote is not self.remote or wake != self.wake:
            self.cancel()
            self.input = ""
            self.power_after = 0
            self.standby_until = 0
            self.departing = self.pulse = None
        self.remote = remote
        self.data = data or {}
        self.wake = wake
        self.speed = speed
        now = time.monotonic()
        if self.text and not remote.queue:
            self.type_next()
        pulse = (remote.transmitted, remote.queue[0]) if remote and remote.busy and remote.queue else None
        current, signal = handset.source(self.data)
        if pulse and pulse != self.pulse:
            name = BUTTON.get(pulse[1]) or BUTTON[pulse[1][:1]]  # a held key looks like its tap
            # Power blanks the display before the controller cuts board
            # power. Only the board transition can confirm standby.
            self.standby_until = now + 30 * speed if name == "power" and not wake else 0
            # A press is feedback only. Never turn it into a second transmission.
            if name in handset.SHORTCUTS or name in ("power", "livetv"):
                # Home can leave a stale No Signal banner for several seconds
                # before the stock launcher paints anything. Suppress that one
                # source while switching. Still accept a different input at once.
                launch = name in handset.APPS or name in ("home", "livetv")
                self.departing = (current or self.input, now + (15 if launch else 2) * speed)
                self.input = ""
            self.pressed.emit(name)
        self.pulse = pulse
        if self.departing and current == self.departing[0] and now < self.departing[1]:
            signal = ""
        elif current:
            self.input = current
            self.departing = None
        screen_off = self.data.get("sockets", {}).get("screen_off", False)
        pending_power = screen_off and now < self.standby_until
        state = dict(ready=bool(remote and remote.ready), wake=wake,
                     status="Power requested" if pending_power else status,
                     screenOff=screen_off, pendingPower=pending_power,
                     holding=bool(pulse and pulse[1][1:]),
                     detail=detail, input=self.input, signal=signal, busy=bool(pulse),
                     audio=self.data.get("audio"),
                     power=bool(remote and not remote.queue and now >= self.power_after),
                     pending=len(self.text))
        if state != self.state:
            self.state = state
            self.sync()


class LocalPage(QWebEnginePage):
    def acceptNavigationRequest(self, url, kind, main_frame):
        return main_frame and url.scheme() == "data"


class WebRemote(QWebEngineView):
    def __init__(self, parent):
        super().__init__(parent)
        self.resize(346, 660)
        self.setMinimumHeight(400)
        self.setContextMenuPolicy(Qt.NoContextMenu)
        self.setAcceptDrops(False)
        # A nameless profile stores no browser history, cache or cookies on disk.
        self.profile = QWebEngineProfile(self)
        page = LocalPage(self.profile, self)
        self.setPage(page)
        page.setBackgroundColor(QColor("#151c25"))
        attr = QWebEngineSettings.WebAttribute
        for option in (attr.JavascriptCanOpenWindows, attr.LocalStorageEnabled,
                       attr.LocalContentCanAccessFileUrls, attr.LocalContentCanAccessRemoteUrls,
                       attr.NavigateOnDropEnabled):
            page.settings().setAttribute(option, False)
        self.bridge = Bridge(self, parent.board.model, demo=parent.board.demo)
        self.channel = QWebChannel(self)
        self.channel.registerObject("remote", self.bridge)
        page.setWebChannel(self.channel)
        # Use the Qt resource directly, so the page needs no URL access.
        script = QFile(":/qtwebchannel/qwebchannel.js")
        if not script.open(QIODevice.ReadOnly):
            raise RuntimeError("Qt WebChannel is unavailable")
        html = Path(__file__).with_name("sx7a_remote.html").read_text()
        for suffix in ("css", "js"):
            resource = Path(__file__).with_name("sx7a_remote." + suffix)
            html = html.replace(f"/* Remote {suffix} */", resource.read_text())
        self.setHtml(html.replace("/* Qt WebChannel */", bytes(script.readAll()).decode()))

    def update_state(self, trial, error=None, *, standby=False, data=None, testing=False):
        remote = trial.remote if trial else None
        speed = trial.clock_divisor if trial else 1
        if error:
            self.bridge.show_status(None, "Offline", detail=error)
        elif trial is None:
            self.bridge.show_status(None, "Offline")
        elif trial.stopping:
            self.bridge.show_status(None, "Stopping…")
        elif testing:
            self.bridge.show_status(None, "HDMI test", data=data)
        elif remote.failed:
            self.bridge.show_status(None, "IR timeout", detail="Check the TV before restarting.")
        elif standby:
            wake = remote.standby and not (data or {}).get("sockets", {}).get("contacts")
            self.bridge.show_status(remote if wake else None, "Standby", wake=wake, speed=speed)
        elif not remote.ready:
            self.bridge.show_status(None, "Starting")
        else:
            self.bridge.show_status(remote, "Sending" if remote.queue else "IR ready", data=data, speed=speed)
