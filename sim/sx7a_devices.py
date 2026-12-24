# SPDX-License-Identifier: GPL-2.0-or-later
"""Per-port source controls, the HDMI-CEC device and receiver checks."""
from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import QFrame, QListWidget, QListWidgetItem, QSizePolicy

from . import hdmi, sx7a_cables as cables, sx7a_cec as cec, sx7a_signals as signals
from .sx7a_widgets import Choice, button, label, layout, restyle


class Checks(QFrame):
    """One result set per panel. Only a bench can drive an automatic sweep."""

    def __init__(self, bench):
        super().__init__()
        box = layout(self, gap=7)
        box.addWidget(label("HDMI SIGNAL", "category"))
        self.port = Choice("HDMI input to check", {i: p.name for i, p in enumerate(cables.HDMI)})
        self.plan = Choice("Signal set", hdmi.PLANS if bench else {})
        self.plan.addItem("Current signal", "current")
        self.plan.setVisible(bench)
        box.addWidget(self.port)
        box.addWidget(self.plan)
        self.note = self.caption(box, "muted")
        self.run = button("Run check")
        box.addWidget(self.run)
        self.summary = self.caption(box, "state")
        self.rows = QListWidget()
        self.rows.setObjectName("readings")
        self.rows.setAccessibleName("HDMI signal results")
        self.rows.setMinimumHeight(68)
        self.rows.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Ignored)
        self.rows.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        box.addWidget(self.rows, 1)
        self.detail = self.caption(box, "muted")
        self.offer = self.caption(box, "signalOffer")
        self.space = QFrame()
        box.addWidget(self.space, 1)
        self.rows.currentRowChanged.connect(self.show_result)
        self.port.currentIndexChanged.connect(self.reset)
        self.plan.currentIndexChanged.connect(self.reset)
        self.reset()

    @staticmethod
    def caption(box, style):
        text = label("", style)
        text.setWordWrap(True)
        text.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        box.addWidget(text)
        return text

    def reset(self):
        self.space.show()
        self.results = []
        self.rows.clear()
        self.rows.hide()
        self.detail.clear()
        self.offer.clear()
        self.summary.clear()
        self.passed = 0
        self.total = 1
        if self.plan.currentData() == "current":
            self.note.setText("Read the test pattern selected under Ports. The input stays unchanged.")
        else:
            self.total = len(hdmi.cases(self.port.currentData(), self.plan.currentData()))
            self.note.setText(f"{self.total} SDR patterns on the virtual bench. Restores your input afterward.")

    def busy(self, running):
        self.port.setEnabled(not running)
        self.plan.setEnabled(not running)
        self.run.setText("Stop check" if running else "Run check")

    def report(self, message, warning=False):
        self.summary.setText(message)
        restyle(self.summary, "warning", warning)
        restyle(self.summary, "on", not warning)

    def add(self, result):
        self.results.append(result)
        sig = result.signal
        size = sig.mode.resolution.replace(" ", "")
        color = signals.COLORS[sig.color].removeprefix("YCbCr ")
        valid = not result.failures
        self.passed += int(valid)
        item = QListWidgetItem(f"{'✓' if valid else '✗'}  {size}   {sig.rate}   {color}")
        if not valid:
            item.setForeground(QColor("#ffb08c"))
        self.rows.addItem(item)
        self.space.hide()
        self.rows.show()
        self.rows.setCurrentItem(item)
        self.report(f"{self.passed} passed  ·  {len(self.results)} of {self.total} checked",
                    self.passed < len(self.results))

    def show_result(self, row):
        if not 0 <= row < len(self.results):
            return
        r = self.results[row]
        mode = r.signal.mode
        packet = "AVI" if r.port < 4 else "Converter"
        label = f"{mode.name}  ·  {mode.aspect}  ·  {signals.COLORS[r.signal.color]}"
        measured = f"{r.rate:.3f} Hz" if r.rate is not None else "No timing"
        stages = ("Failed " + ", ".join(r.failures)) if r.failures else f"Lock, route and {packet} verified"
        self.detail.setText(f"{label}\n{measured}  ·  {r.sampling or 'No detail'}\n{stages}")
        self.offer.setText("EDID advertises this format" if r.offer == "Advertised" else r.offer)
        restyle(self.offer, "warning", r.offer != "Advertised")


class CecDevice(QFrame):
    """The HDMI-CEC device at the shown socket, with the buttons that its user could press."""

    changed = Signal(int)
    asked = Signal(int)

    def __init__(self):
        super().__init__()
        box = layout(self, gap=7)
        row = layout(None, True, gap=4)
        row.addWidget(label("CEC device", "socket"), 3)
        self.kind = Choice("HDMI-CEC device", dict(enumerate(cec.KINDS)))
        self.kind.setObjectName("port")
        self.kind.setToolTip("A device with a made-up name on the HDMI-CEC wire. The TV finds it when CEC is on "
                             "in its settings. Board, HDMI-CEC lists what they say.")
        self.kind.activated.connect(lambda _: self.changed.emit(self.kind.currentData()))
        row.addWidget(self.kind, 7)
        box.addLayout(row)
        row = layout(None, True, gap=7)
        self.play = button("Play")
        self.play.setToolTip("The device wakes the TV and asks it to show this input")
        self.standby = button("Standby")
        self.standby.setToolTip("The device sends everything on the CEC wire to standby, the TV too")
        for control, name in ((self.play, cec.PLAY), (self.standby, cec.STANDBY)):
            control.clicked.connect(lambda _, name=name: self.asked.emit(name))
            row.addWidget(control, 1)
        box.addLayout(row)
        self.shown = None

    def show_kind(self, kind):
        self.kind.setCurrentIndex(self.kind.findData(kind))
        if kind != self.shown:
            self.shown = kind
            self.report(None)  # until the controller has seen it
        restyle(self.kind, "connected", bool(kind))
        self.play.setVisible(kind == cec.PLAYER)
        self.standby.setVisible(bool(kind))

    def report(self, device):
        """Only a device with a logical address can speak."""
        ready = device is not None and device.kind == self.kind.currentData() and device.registered
        self.play.setEnabled(ready)
        self.standby.setEnabled(ready)


class Source(QFrame):
    """One HDMI generator. A change always selects one complete waveform."""

    changed = Signal()
    audio_changed = Signal()

    def __init__(self, port):
        super().__init__()
        self.setObjectName("generator")
        self.port = port
        self.modes = signals.SOURCES[port]
        box = layout(self, margins=(9, 8, 9, 8), gap=4)
        self.controls = []
        for name in ("Resolution", "Refresh", "Color", "Audio"):
            row = layout(None, True, gap=4)
            row.addWidget(label(name, "socket"), 3)
            obj = Choice(f"HDMI {port + 1} · {name}", {})
            obj.setObjectName("port")
            obj.setMinimumContentsLength(1)
            obj.setSizeAdjustPolicy(Choice.AdjustToMinimumContentsLengthWithIcon)
            obj.view().setMinimumWidth(200)
            if name == "Audio":
                self.audio = obj
                obj.addItem("Off", 0)
                for i in range(1, cables.SOUNDS + 1):
                    obj.addItem(cables.sound_name(i), i)
                obj.activated.connect(lambda _: self.audio_changed.emit())
            else:
                obj.activated.connect(self.edit)
                self.controls.append(obj)
            row.addWidget(obj, 7)
            box.addLayout(row)
        self.size, self.timing, self.color = self.controls
        self.note = label("", "signalClock")
        self.note.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        box.addWidget(self.note)
        self.offer = label("", "signalOffer")
        self.offer.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.offer.setWordWrap(True)
        box.addWidget(self.offer)
        self.sound = label("", "signalOffer")
        self.sound.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)
        self.sound.setWordWrap(True)
        self.sound.hide()
        box.addWidget(self.sound)
        unique = {sig.mode.resolution: (sig.mode.height, sig.mode.image_width, not sig.mode.interlaced)
                  for sig in self.modes.values()}
        for text in sorted(unique, key=unique.get, reverse=True):
            self.size.addItem(text, text)
        self.select(signals.DEFAULT)
        self.hide()

    def edit(self):
        candidates = [s for s in self.modes.values() if s.mode.resolution == self.size.currentData()]
        self.select(self.nearest(candidates, self.timing.currentData(), self.color.currentData()).word)
        self.changed.emit()

    def nearest(self, candidates, timing, color):
        """The candidate closest to the selected signal, with this timing and color if possible."""
        current = self.modes[self.word]

        def rank(s):
            return ((s.word & 511) != timing, abs(s.hz - current.hz), s.mode.aspect != current.mode.aspect,
                    s.color != color, s.mode.code)

        return min(candidates, key=rank)

    def report(self, caps, audio=None):
        text = self.modes[self.word].offer(caps)
        if text == "Advertised":
            text = f'Advertised · {caps["clock"]} MHz EDID limit'
        if self.offer.text() != text:
            self.offer.setText(text)
            restyle(self.offer, "warning", text.startswith("Forced"))
        details = self.modes[self.word].link_report(caps)
        details.extend(["A forced test signal can exceed the TV’s current EDID.",
                        "Check receiver lock and readback separately."])
        if caps:
            for field, title in (("pcm", "PCM"), ("ac3", "Dolby Digital"), ("eac3", "Dolby Digital Plus")):
                if count := caps.get(field):
                    details.append(f"EDID · {title} up to {count} channels")
        if self.port == 4:
            details.append("HDMI 5 reports whole kHz through its converter. The reply omits bit depth.")
        self.offer.setToolTip("\n".join(details))
        mode = self.audio.currentData()
        enabled = self.audio.isEnabled()
        tip = ("The converter reports whole kHz. The TV sees 44 kHz for 44.1 kHz."
               if self.port == 4 else "A stereo test tone. Only formats in the active EDID start a stream.")
        self.audio.setToolTip(tip if enabled else "Connect a source to enable audio.")
        self.sound.setVisible(enabled and bool(mode))
        if not enabled or not mode:
            return
        warning = False
        name = entry[0] if (entry := cables.coded(mode)) else "PCM"
        if not caps:
            line = f"{name} · waiting for EDID"
        elif not cables.sound_offered(caps, mode):
            line, warning = f"{name} off · format missing from EDID", True
        elif not audio or audio["port"] != self.port + 1 or audio["mode"] != mode:
            line = f"{name} · waiting for receiver lock"
        elif self.port == 4:
            if not audio["valid"]:
                line, warning = "HDMI 5 · invalid converter status", True
            elif audio["status_read"]:
                line = f'HDMI 5 · driver read {audio["khz"]} kHz status'
            else:
                line = "HDMI 5 · waiting for driver status read"
        elif not audio["valid"]:
            line, warning = f"{name} · invalid packet or clock", True
        else:
            reads = [title for title, field in (("packet", "packet_read"), ("clock", "clock_read"),
                                                 ("rate", "rate_read"), ("detector", "detector_read")) if audio[field]]
            stage = "driver read " + ", ".join(reads) if reads else "waiting for driver read"
            line = f"{name} · {stage}"
        if line != self.sound.text():
            self.sound.setText(line)
            restyle(self.sound, "warning", warning)

    def select(self, word):
        self.word = word
        signal = self.modes[word]
        self.size.setCurrentIndex(self.size.findData(signal.mode.resolution))
        self.timing.clear()
        self.color.clear()
        for s in self.modes.values():
            if s.mode.resolution != signal.mode.resolution:
                continue
            timing = s.word & 511
            if self.timing.findData(timing) < 0:
                suffix = s.mode.name if s.mode.code >= 240 else s.mode.aspect
                self.timing.addItem(f"{s.rate} · {suffix}", timing)
            if timing == word & 511:
                self.color.addItem(signals.COLORS[s.color], s.color)
        self.timing.setCurrentIndex(self.timing.findData(word & 511))
        self.color.setCurrentIndex(self.color.findData(signal.color))
        self.color.setEnabled(self.color.count() > 1)
        m = signal.mode
        cols, rows = m.total
        clock = f"{float(signal.tmds) / 1e6:.3f}".rstrip("0").rstrip(".")
        self.note.setText(f"{m.name}  ·  {clock} MHz TMDS  ·  8-bit")
        self.note.setToolTip(f"Total raster {cols} × {rows}. Pixel clock {float(signal.pixels) / 1e6:.3f} MHz")
