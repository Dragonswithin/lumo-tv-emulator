# SPDX-License-Identifier: GPL-2.0-or-later
"""The side panel with virtual ports, board readings and bench checks.

`Inputs` changes cables, test sources, HDMI-CEC devices, USB drives and the light
level of one running board, and shows what sim/board_monitor.py makes of its
readings. sim/desktop.py owns the panel and calls `update_state` with a
fresh `Machine.observe()`, so nothing here reads the board on its own. For
the optical socket and a sound bar on the HDMI return channel it shows the
line of sim/optical.py and holds the button that records, which the window stops with the board like the stereo test.
`connect_port`, `connect_usb` and `readings` also serve an assistant's
commands (sim/command_changes.py and sim/command_reads.py), and so does
`ask_cec`.
`EventHistory` keeps the last 64 changes that sim/events.py reports. All
of it belongs to the Qt thread.
"""
from PySide6.QtCore import Qt
from PySide6.QtGui import QTextCursor
from PySide6.QtWidgets import (QButtonGroup, QFileDialog, QFrame, QPlainTextEdit, QScrollArea, QSizePolicy, QSlider,
                               QStackedWidget, QWidget)

from . import board_monitor, events, light, optical, sx7a_cables as cables, sx7a_format, sx7a_hdcp
from .stereo import StereoTest
from .sx7a_cec import press_button
from .sx7a_devices import CecDevice, Checks, Source
from .sx7a_widgets import Choice, button, frame, label, layout, restyle, speed_label


class EventHistory(QPlainTextEdit):
    """Follow new events unless the reader has scrolled up."""

    def __init__(self):
        super().__init__()
        self.saved_top = None
        self.setReadOnly(True)
        self.setAccessibleName("Recent hardware events")
        self.setToolTip("Last 64 changes. CPU sessions use the C52 clock at observation. "
                        "Start precedes its first tick. A cold boot restarts this clock. "
                        "The hardware bench uses bench seconds.")
        self.setMaximumBlockCount(64)
        self.setSizePolicy(QSizePolicy.Preferred, QSizePolicy.Ignored)
        self.setMinimumHeight(98)

    def resizeEvent(self, event):
        bar = self.verticalScrollBar()
        follow = bar.value() == bar.maximum()
        super().resizeEvent(event)
        if follow:
            bar.setValue(bar.maximum())

    def hideEvent(self, event):
        # Qt scrolls to the last appended line on show, even when the
        # reader had scrolled back before switching tabs. A cursor tracks
        # the same event as older blocks roll off the front of the log.
        bar = self.verticalScrollBar()
        self.saved_top = None
        if bar.value() < bar.maximum():
            block = self.firstVisibleBlock()
            self.saved_top = QTextCursor(block), bar.value() - block.firstLineNumber()
        super().hideEvent(event)

    def showEvent(self, event):
        super().showEvent(event)
        bar = self.verticalScrollBar()
        if self.saved_top is None:
            bar.setValue(bar.maximum())
        else:
            cursor, offset = self.saved_top
            bar.setValue(cursor.block().firstLineNumber() + offset)
            self.saved_top = None


class Inputs(QFrame):
    def __init__(self, board):
        super().__init__()
        self.board = board
        self.setObjectName("side")
        self.setFixedWidth(269)
        root = layout(self, margins=(9, 10, 9, 8), gap=6)
        tabs = frame("tabs")
        tab_row = layout(tabs, True, margins=(3, 3, 3, 3), gap=3)
        self.sections = QButtonGroup(self)
        self.pages = QStackedWidget()
        root.addWidget(tabs)
        root.addWidget(self.pages, 1)
        self.sections.idClicked.connect(self.pages.setCurrentIndex)
        box = self.section(tab_row, "Ports")
        self.sections.button(0).setChecked(True)
        box.addWidget(label("VIDEO & AUDIO", "category"))
        self.port = Choice("Connector", {i: p.name for i, p in enumerate(cables.SOCKETS)})
        self.plug = Choice("Attached device", {})
        box.addWidget(self.port)
        box.addWidget(self.plug)
        self.sources = QStackedWidget()
        for i in range(5):
            source = Source(i)
            if board.cables.devices[i] > 1:
                source.select(board.cables.devices[i])
            source.audio.setCurrentIndex(source.audio.findData(board.cables.audio[i]))
            source.changed.connect(lambda i=i: self.set_device(i, self.source(i).word))
            source.audio_changed.connect(lambda i=i: self.audio(i))
            self.sources.addWidget(source)
        box.addWidget(self.sources)
        self.form = Choice("Signal format", {})
        self.form.setObjectName("port")
        self.form.setToolTip("HDR10 and HLG announce HDR with 10-bit color. DVI sends no information about the picture and "
                             "no sound. The chart looks the same in each.")
        self.form.activated.connect(lambda _: self.set_format(self.port.currentIndex(), self.form.currentData()))
        box.addWidget(self.form)
        self.hdcp = Choice("Copy protection", {i: name if i else "No copy protection"
                                               for i, name in enumerate(sx7a_hdcp.KINDS)})
        self.hdcp.setObjectName("port")
        self.hdcp.setToolTip("The source sends no picture before the TV has answered its HDCP request. It has no "
                             "real key, and nothing is encrypted.")
        self.hdcp.activated.connect(lambda _: self.set_hdcp(self.port.currentIndex(), self.hdcp.currentData()))
        box.addWidget(self.hdcp)
        self.route = button("Select HDMI 1", "input")
        self.route.setToolTip("Send a discrete infrared input key")
        self.route.clicked.connect(lambda: board.remote.submit(f"hdmi{self.port.currentIndex()+1}"))
        box.addWidget(self.route)
        self.cec = CecDevice()
        self.cec.changed.connect(lambda kind: self.set_cec(self.port.currentIndex(), kind))
        self.cec.asked.connect(lambda button: self.ask_cec(self.port.currentIndex(), button))
        box.addWidget(self.cec)
        self.stereo = StereoTest()
        box.addWidget(self.stereo)
        self.info = label("", "muted")
        self.info.setWordWrap(True)
        box.addWidget(self.info)
        self.recorder = button("", "loud")
        self.recording = optical.Recording(self.recorder, self.record, self.recording_file, self.port.currentIndex)
        box.addWidget(self.recorder)
        self.usb_controls = []
        if not board.driver:
            box.addWidget(label("USB  ·  READ ONLY", "category"))
            for i in range(len(board.usb.buses)):
                row = layout(None, True, gap=7)
                row.addWidget(label(f"USB {i+1}", "socket"))
                control = Choice(f"USB {i+1}", {})
                control.activated.connect(lambda _, i=i: self.set_usb(i))
                self.usb_controls.append(control)
                row.addWidget(control, 1)
                box.addLayout(row)
            self.usb_note = label("", "status")
            self.usb_note.setWordWrap(True)
            box.addWidget(self.usb_note)
            self.refresh_usb()
        box.addStretch(1)
        box = self.section(tab_row, "Board")
        box.addWidget(label("BOARD MONITOR", "category"))
        topics = board_monitor.TOPICS
        if board.driver:
            topics = {key: topics[key] for key in ("overview", "capture", "amp", "limits")}
        self.topic = Choice("Board monitor", topics)
        box.addWidget(self.topic)
        self.period = frame("tabs")
        periods = layout(self.period, True, margins=(3, 3, 3, 3), gap=3)
        self.live = button("Live", role="tab")
        self.previous = button("Last boot", role="tab")
        for choice in (self.live, self.previous):
            choice.setCheckable(True)
            choice.setAutoExclusive(True)
            periods.addWidget(choice, 1)
        self.live.setChecked(True)
        self.previous.setToolTip("Readings at the last main board power loss in this session.")
        self.period.hide()
        box.addWidget(self.period)
        self.observations = None
        self.ambient = QFrame()
        controls = layout(self.ambient, gap=6)
        controls.addWidget(label("AMBIENT LIGHT", "category"))
        box.addWidget(self.ambient)
        self.sensor = Choice("Light sensor", {0: "Disconnected", 1: "JSA1130  ·  Raw counts"})
        self.sensor.setCurrentIndex(int(light.light_status(board.video) is not None))
        self.sensor.setEnabled(board.driver)
        self.slider = QSlider(Qt.Horizontal)
        self.slider.setRange(0, light.LIGHT_MAX)
        self.slider.setValue((light.light_status(board.video) or {"level": 512})["level"])
        self.slider.setAccessibleName("Ambient light level")
        self.readout = label("", "muted")
        controls.addWidget(self.sensor)
        controls.addWidget(self.slider)
        controls.addWidget(self.readout)
        self.sensor.setVisible(board.driver)
        self.slider.valueChanged.connect(self.light_changed)
        self.sensor.currentIndexChanged.connect(self.light_changed)
        self.light_changed()
        self.probes = label("", "clock")
        self.probes.setWordWrap(True)
        box.addWidget(self.probes)
        self.topic.currentIndexChanged.connect(self.show_probes)
        self.previous.toggled.connect(self.show_probes)
        box.addWidget(label("RECENT EVENTS", "category"))
        self.changes = events.Changes()
        self.history = EventHistory()
        box.addWidget(self.history, 1)
        self.checks = Checks(board.driver)
        self.section(tab_row, "Checks").addWidget(self.checks, 1)
        self.port.currentIndexChanged.connect(self.change_port)
        self.plug.currentIndexChanged.connect(self.change_plug)
        self.change_port()

    def section(self, row, name):
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        content = QWidget()
        scroll.setWidget(content)
        tab = button(name, role="tab")
        tab.setCheckable(True)
        self.sections.addButton(tab, self.pages.addWidget(scroll))
        row.addWidget(tab, 1)
        return layout(content, margins=(3, 0, 5, 6), gap=8)

    def source(self, index):
        return self.sources.widget(index)

    def refresh_usb(self):
        for i, control in enumerate(self.usb_controls):
            control.clear()
            for kind, name in self.board.usb.options(i).items():
                control.addItem(name, kind)
            control.setCurrentIndex(control.findData(self.board.usb.selected[i]))

    def connect_usb(self, index, choice):
        """Plug a drive in and show what is connected then, also after a refusal."""
        try:
            self.board.usb.set_port(index, choice)
            self.usb_note.clear()
        finally:
            self.refresh_usb()

    def set_usb(self, index):
        try:
            self.connect_usb(index, self.usb_controls[index].currentData())
        except (ValueError, OSError, RuntimeError) as exc:
            self.usb_note.setText(str(exc))

    def change_port(self):
        self.stereo.stop()
        i = self.port.currentIndex()
        if i < len(cables.HDMI) and not self.checks.results:
            self.checks.port.setCurrentIndex(i)
        self.plug.blockSignals(True)
        self.plug.clear()
        self.plug.addItem("Disconnected", 0)
        for j, title in enumerate(cables.SOCKETS[i].devices, 1):
            self.plug.addItem(title, j)
        if i < 5:
            self.plug.addItem("Test pattern", 2)
            self.plug.addItem("Moving pattern", 3)
            self.sources.setCurrentIndex(i)
            self.form.clear()
            for kind in sx7a_format.offered(i):
                self.form.addItem(sx7a_format.KINDS[kind], kind)
            self.route.setText(f"Select HDMI {i + 1}")
        current = self.board.cables.devices[i]
        if i < 5 and current > 1:
            current = 3 if self.board.monitor.moving & (1 << i) else 2
        self.plug.setCurrentIndex(self.plug.findData(current))
        self.plug.blockSignals(False)
        self.refresh()

    def refresh(self):
        i = self.port.currentIndex()
        diagnostic = i < 5 and (self.board.demo or self.board.driver)
        pattern = i < 5 and self.plug.currentData() in (2, 3)
        show = diagnostic and pattern and bool(self.board.cables.audio[i])
        self.show_cec(i)
        self.stereo.setVisible(show)
        self.info.setVisible(not show)
        self.sources.setVisible(pattern)
        self.hdcp.setVisible(pattern and i < sx7a_hdcp.PORTS and not self.board.driver)
        self.form.setVisible(pattern and not self.board.driver)
        if i < 5:
            self.form.setCurrentIndex(self.form.findData(self.board.cables.formats[i]))
        if i < sx7a_hdcp.PORTS:
            self.hdcp.setCurrentIndex(self.board.cables.hdcp[i])
        self.route.setVisible(i < 5)
        self.recorder.setVisible(self.receiving())
        restyle(self.plug, "connected", bool(self.plug.currentData()))
        if self.receiving():
            self.info.setText(optical.summary(self.observations and self.observations["optical"]))
        elif i == cables.OPTICAL and not self.board.driver:
            self.info.setText("Connect the receiver to see what the TV sends.")
        elif i >= 5:
            self.info.setText("Cable state only. No signal passes through it.")
        elif self.plug.currentData() == 1:
            self.info.setText("5 V presence only. Select Test pattern for a video signal.")
        elif pattern and not sx7a_format.fits(self.signal(i), self.board.cables.formats[i]):
            self.info.setText(f"{sx7a_format.KINDS[self.board.cables.formats[i]]} cannot carry this signal. Choose "
                              "another color encoding.")
        elif pattern:
            self.info.setText("Choose an audio format to enable the stereo test." if diagnostic else
                              "Test chart with an optional tone. Select the input to view it.")
        else:
            self.info.setText("Choose a test pattern or a 5 V plug to connect this port.")

    def receiving(self):
        """Whether the device at the shown port gets the TV's sound. The bench has no sound processors."""
        i = self.port.currentIndex()
        if self.board.driver or not self.board.cables.devices[i]:
            return False
        return i == cables.OPTICAL or bool(self.observations and optical.outlet(i, self.observations))

    def recording_file(self):
        name = "optical-out.wav" if self.port.currentIndex() == cables.OPTICAL else "return-channel.wav"
        return QFileDialog.getSaveFileName(self, "Record the TV's sound", name,
                                           "WAV sound (*.wav)", options=QFileDialog.DontResolveSymlinks)[0]

    def change_plug(self):
        self.plug_in(self.port.currentIndex(), self.plug.currentData())
        self.refresh()

    def plug_in(self, i, kind):
        """Connect one entry of the Attached device list. Patterns use the port's own signal."""
        if i < 5:
            self.board.monitor.motion(i, kind == 3)
        device = self.source(i).word if i < 5 and kind in (2, 3) else kind
        if self.board.cables.devices[i] != device:
            self.set_device(i, device)

    def connect_port(self, i, kind, *, word=None, audio=None, cec=None, hdcp=None, form=None):
        """Set a port that these controls need not show, with a signal and tone for an HDMI
        pattern and a device on the CEC wire."""
        if form is not None:
            self.board.cables.formats[i] = form
        if word is not None:
            self.source(i).select(word)
        self.plug_in(i, kind)
        if form is not None:
            self.board.cables.publish(self.board.video)
        if audio is not None:
            tones = self.source(i).audio
            tones.setCurrentIndex(tones.findData(audio))
            self.audio(i)
        if cec is not None:
            self.set_cec(i, cec)
        if hdcp is not None:
            self.set_hdcp(i, hdcp)
        if i == self.port.currentIndex():
            self.change_port()

    def set_device(self, i, device):
        self.stereo.stop()
        self.board.cables.connect(self.board.video, cables.packet(i, device))
        self.board.cables.publish_cec(self.board.link)  # it comes and goes with its cable

    def show_cec(self, i):
        # The bench has no controller, whose process runs the CEC wire.
        self.cec.setVisible(i < 5 and bool(self.plug.currentData()) and not self.board.driver)
        if i < 5:
            self.cec.show_kind(self.board.cables.cec[i])

    def set_cec(self, i, kind):
        self.board.cables.cec[i] = kind
        self.board.cables.publish_cec(self.board.link)
        self.show_cec(self.port.currentIndex())

    def signal(self, i):
        return self.source(i).modes[self.source(i).word]

    def set_format(self, i, kind):
        """Change the format, and the color encoding too if the format has no room for the present one."""
        source = self.source(i)
        self.board.cables.formats[i] = kind
        word = sx7a_format.fitting(source.modes.values(), self.signal(i), kind).word
        if word != source.word:
            source.select(word)
            self.set_device(i, word)
        self.board.cables.publish(self.board.video)
        self.refresh()

    def set_hdcp(self, i, kind):
        self.board.cables.hdcp[i] = kind
        self.board.cables.publish(self.board.video)

    def ask_cec(self, i, button):
        """Press a button on the CEC device. False while the controller has not taken the last one."""
        return press_button(self.board.link, i, button)

    def audio(self, i):
        self.stereo.stop()
        mode = self.source(i).audio.currentData()
        self.board.cables.connect(self.board.video, cables.audio_packet(i, mode))
        self.refresh()

    def light_changed(self):
        attached = bool(self.sensor.currentData())
        self.slider.setVisible(attached)
        light.set_light(self.board.video, self.slider.value() if attached else None)

    def update_state(self, data):
        sockets = data["sockets"]
        ports = sockets["cables"]
        i = self.port.currentIndex()
        self.route.setEnabled(self.board.remote.ready)
        if not self.stereo.isHidden():
            self.stereo.update_state(self.board, data, i + 1)
        if i < 5 and self.sources.isVisible():
            self.source(i).report(ports.get("profiles", [None] * 5)[i],
                                  ports.get("converter_status" if i == 4 else "audio"))
        if i < 5 and self.cec.isVisible():
            report = ports.get("cec")
            self.cec.report(report and report.devices[i])
        raw = sockets["light"]
        if raw is None:
            note = "No sensor attached" if self.board.driver else "Attach on the bench before boot."
        else:
            samples = raw["samples"]
            note = f'{raw["level"]} / 4095   ·   {samples} sample' + ("" if samples == 1 else "s")
        self.readout.setText(note)
        heard, self.observations = self.receiving(), data
        self.recording.poll(self.board, data)
        if self.receiving() != heard:  # The TV opened or closed the return channel.
            self.refresh()
        elif heard:
            self.info.setText(optical.summary(data["optical"]))
        self.show_probes()
        if changes := self.changes.sample(self.board, data):
            self.record(*changes)

    def show_probes(self):
        if self.observations is not None:
            topic = self.topic.currentData()
            last = None if self.board.driver else self.board.last_boot
            self.period.setVisible(last is not None)
            review = last is not None and self.previous.isChecked()
            self.ambient.setVisible(topic == "overview" and not review)
            self.probes.setText("\n".join(self.readings(topic, last if review else None)))

    def readings(self, topic, last=None):
        """The board monitor's lines for one topic, live or from a BootReport."""
        if last is None:
            usb = () if self.board.driver else self.board.usb.selected
            return board_monitor.describe(topic, self.observations, usb)
        rate = speed_label(last.divisor)
        stop = (f"C52 stop      {last.stop_seconds:,.3f} s"
                if last.stop_seconds is not None else "C52 stop time unavailable")
        return [stop, f"Scaled host   {last.seconds:,.1f} s  ·  {rate}", "", *last.topics[topic]]

    def record(self, *changes):
        stamp = events.timestamp(self.board)
        self.history.appendPlainText("\n".join(f"{stamp}  {msg}" for msg in changes))
