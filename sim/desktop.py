# SPDX-License-Identifier: GPL-2.0-or-later
"""Qt display, physical contacts, infrared handset and virtual inputs."""

from pathlib import Path

from PySide6.QtCore import QEvent, Qt, QTimer
from PySide6.QtGui import QIcon, QShortcut, QTextCursor
from PySide6.QtWidgets import (QApplication, QButtonGroup, QFrame, QMainWindow, QMenu, QMessageBox,
                               QPlainTextEdit, QScrollArea, QSizePolicy, QSlider, QStackedWidget, QWidget)

from . import board_monitor, events, hdmi, light, network, profile, sx7a_mixer
from .machine import CLOCK_DIVISORS
from .stereo import StereoTest
from . import sx7a_cables as cables, sx7a_signals as signals, sx7b_display as planes
from .sx7a_devices import Checks, Source
from .sx7a_web import WebRemote
from .sx7a_widgets import Choice, KeyStrip, Panel, button, label, layout, restyle

TITLE = "Lumo TV Emulator"
APP_ID = "org.lumotv.Emulator.Public"


def speed_label(divisor):
    return "1×" if divisor == 1 else f"1/{divisor}×"


def mode_label(board):
    mode = "Hardware bench" if board.driver else f"Local card  ·  {network.NETWORKS[board.uplinks.mode]}"
    if board.demo:
        mode = "CPU demo"
    if board.clock_divisor != 1:
        mode += f"  ·  1/{board.clock_divisor} speed"
    return mode


def local_files(event):
    urls = event.mimeData().urls()
    if 1 <= len(urls) <= 2 and all(url.isLocalFile() and not url.host() for url in urls):
        return [url.toLocalFile() for url in urls]
    return []


def application():
    app = QApplication([TITLE])
    app.setStyle("Fusion")
    app.setApplicationName(TITLE)
    app.setDesktopFileName(APP_ID)
    app.setWindowIcon(QIcon(str(Path(__file__).with_name("sx7a_icon.svg"))))
    app.setStyleSheet(Path(__file__).with_name("sx7a_desktop.qss").read_text())
    return app


def frame(name):
    obj = QFrame()
    obj.setObjectName(name)
    return obj


class EventHistory(QPlainTextEdit):
    """Follow new events unless the reader has scrolled up."""

    def __init__(self):
        super().__init__()
        self.saved_top = None
        self.setReadOnly(True)
        self.setAccessibleName("Recent hardware events")
        self.setToolTip("Last 64 hardware changes. Times are observed in simulated seconds.")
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
        self.route = button("Select HDMI 1", "input")
        self.route.setToolTip("Send a discrete infrared input key")
        self.route.clicked.connect(lambda: board.remote.submit(f"hdmi{self.port.currentIndex()+1}"))
        box.addWidget(self.route)
        self.stereo = StereoTest()
        box.addWidget(self.stereo)
        self.info = label("", "muted")
        self.info.setWordWrap(True)
        box.addWidget(self.info)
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

    def set_usb(self, index):
        try:
            self.board.usb.set_port(index, self.usb_controls[index].currentData())
            self.usb_note.clear()
        except (ValueError, OSError, RuntimeError) as exc:
            self.usb_note.setText(str(exc))
        self.refresh_usb()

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
            self.sources.setCurrentIndex(i)
            self.route.setText(f"Select HDMI {i + 1}")
        current = self.board.cables.devices[i]
        self.plug.setCurrentIndex(2 if i < 5 and current > 1 else current)
        self.plug.blockSignals(False)
        self.refresh()

    def refresh(self):
        i = self.port.currentIndex()
        diagnostic = i < 5 and (self.board.demo or self.board.driver)
        show = diagnostic and self.plug.currentData() == 2 and bool(self.board.cables.audio[i])
        self.stereo.setVisible(show)
        self.info.setVisible(not show)
        self.sources.setVisible(i < 5 and self.plug.currentData() == 2)
        self.route.setVisible(i < 5)
        restyle(self.plug, "connected", bool(self.plug.currentData()))
        if i >= 5:
            self.info.setText("Cable state only. Analog and optical waveforms are still unimplemented.")
        elif self.plug.currentData() == 1:
            self.info.setText("5 V presence only. Select Test pattern for a video signal.")
        elif self.plug.currentData() == 2:
            self.info.setText("Choose an audio format to enable the stereo test." if diagnostic else
                              "SDR chart with optional silent PCM. Select the input to view it.")
        else:
            self.info.setText("Choose a test pattern or a 5 V plug to connect this port.")

    def change_plug(self):
        i = self.port.currentIndex()
        kind = self.plug.currentData()
        self.set_device(i, self.source(i).word if i < 5 and kind == 2 else kind)
        self.refresh()

    def set_device(self, i, device):
        self.stereo.stop()
        self.board.cables.connect(self.board.video, cables.packet(i, device))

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
        raw = sockets["light"]
        if raw is None:
            note = "No sensor attached" if self.board.driver else "Attach on the bench before boot."
        else:
            samples = raw["samples"]
            note = f'{raw["level"]} / 4095   ·   {samples} sample' + ("" if samples == 1 else "s")
        self.readout.setText(note)
        self.observations = data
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
            if review:
                rate = speed_label(last.divisor)
                lines = [f"At {last.seconds:.1f} s  ·  {rate}", "", *last.topics[topic]]
            else:
                usb = () if self.board.driver else self.board.usb.selected
                lines = board_monitor.describe(topic, self.observations, usb)
            self.probes.setText("\n".join(lines))

    def record(self, *changes):
        stamp = f"{self.board.elapsed_ns / 1e9:.1f}s"
        self.history.appendPlainText("\n".join(f"{stamp}  {msg}" for msg in changes))


class Window(QMainWindow):
    BOTH_PANELS = 1150

    def __init__(self, board, *, load_card=None, end_session=None, save_card=None):
        super().__init__()
        self.board = board
        self.current = None
        self.mixer = sx7a_mixer.History()
        self.mixer_boot = None
        self.overlay_hidden = False
        self.last = None
        self.layers = "Waiting for scanout"
        self.setWindowTitle(TITLE)
        self.resize(1480, 870)
        main = QWidget()
        main.setObjectName("desktop")
        self.setCentralWidget(main)
        root = layout(main)
        bar = frame("bar")
        header = layout(bar, True, margins=(16, 9, 14, 9), gap=10)
        self.brand = label(TITLE, "brand")
        header.addWidget(self.brand)
        header.addSpacing(6)
        self.model = Choice("Hardware model", {code: model.title for code, model in profile.MODELS.items()})
        self.model.setCurrentIndex(self.model.findData(board.model.code))
        self.model.setToolTip(board.model.board)
        self.model.setEnabled(board.driver)
        self.model.setFixedWidth(170)
        header.addWidget(self.model)
        self.mode = label(mode_label(board), "state")
        restyle(self.mode, "on", True)
        self.open_card = None
        self.pause = None
        self.cold_boot = None
        self.save_card = None
        self.end_session = None
        self.session_menu = None
        self.load_card = load_card
        if load_card is not None:
            self.setAcceptDrops(True)
            self.open_card = button("Firmware…", "folder")
            self.open_card.setToolTip("Choose a base card, add an optional USB update or run the CPU demo.")
            self.open_card.clicked.connect(lambda: load_card())
            header.addWidget(self.open_card)
        if not board.driver:
            session = button("Session  ▾", "folder")
            session.setAccessibleName("Session")
            menu = self.session_menu = QMenu(session)
            self.pause = menu.addAction("Pause")
            self.pause.setEnabled(False)
            self.pause.triggered.connect(self.toggle_pause)
            self.cold_boot = menu.addAction("Cold boot · Standby required")
            self.cold_boot.setEnabled(False)
            self.cold_boot.setToolTip("Restart all processors including the C52. Keep the working card and cables.")
            self.cold_boot.triggered.connect(lambda: self.restart())
            self.speeds = menu.addMenu("Cold boot at another speed")
            self.speeds.menuAction().setVisible(False)
            for divisor in CLOCK_DIVISORS:
                action = self.speeds.addAction(f"Cold boot at {speed_label(divisor)}")
                action.setData(divisor)
            self.speeds.triggered.connect(lambda action: self.restart(action.data()))
            if save_card:
                self.save_card = menu.addAction("Save card · Standby required")
                self.save_card.setEnabled(False)
                self.save_card.triggered.connect(save_card)
            if end_session:
                menu.addSeparator()
                self.end_session = menu.addAction("End session")
                self.end_session.triggered.connect(end_session)
            session.setMenu(menu)
            session.setToolTip("Pause the TV, cold boot or save a card in standby, or end this session.")
            header.addWidget(session)
        header.addStretch()
        header.addWidget(self.mode)
        header.addSpacing(4)
        views = frame("tabs")
        group = layout(views, True, margins=(3, 3, 3, 3), gap=3)
        self.show_ports = button("Hardware", "ports", role="view")
        self.show_ports.setToolTip("Show ports, board sensors and diagnostics")
        self.show_remote = button("Remote", "remote", role="view")
        for obj in (self.show_ports, self.show_remote):
            obj.setCheckable(True)
            obj.setChecked(True)
            group.addWidget(obj)
        header.addWidget(views)
        root.addWidget(bar)
        area = layout(None, True, margins=(12, 12, 12, 12), gap=12)
        root.addLayout(area, 1)
        self.inputs = Inputs(board)
        self.sweep = None
        self.inputs.checks.run.clicked.connect(self.toggle_check)
        area.addWidget(self.inputs)
        self.show_ports.toggled.connect(lambda show: self.view(self.inputs, self.show_remote, show))
        middle = layout(None, gap=10)
        area.addLayout(middle, 1)
        screen = frame("screen")
        viewer = layout(screen, margins=(9, 8, 9, 8), gap=6)
        middle.addWidget(screen, 1)
        self.panel = Panel(board.model)
        viewer.addWidget(self.panel, 1)
        footer = layout(None, True, gap=10)
        self.status = label("", "state")
        self.activity = label("", "muted")
        footer.addWidget(self.status)
        footer.addStretch()
        footer.addWidget(self.activity)
        self.native = button("1∶1")
        self.native.setToolTip("Inspect native source pixels. Drag the chart to pan.")
        self.native.setCheckable(True)
        self.native.toggled.connect(self.panel.inspect)
        footer.addWidget(self.native)
        viewer.addLayout(footer)
        self.keys = KeyStrip(driver=board.driver, demo=board.demo)
        self.keys.send.connect(board.keypad.command)
        middle.addWidget(self.keys)
        self.remote = WebRemote(self)
        self.panel.navigate.connect(self.remote.bridge.key)
        self.remote.setFixedWidth(332)
        area.addWidget(self.remote)
        self.show_remote.toggled.connect(lambda show: self.view(self.remote, self.show_ports, show))
        self.panel.expand.connect(self.expand)
        self.restore = QShortcut("Escape", self)
        self.restore.activated.connect(self.shrink)
        self.restore.setEnabled(False)
        self.expanded = None
        available = self.screen().availableGeometry()
        if available.width() < 1320:
            self.show_ports.setChecked(False)
        self.setMinimumWidth(780)
        self.resize(min(1480, available.width() - 24), min(870, available.height() - 60))
        self.timer = QTimer(self, interval=16)
        self.timer.timeout.connect(self.tick)
        self.timer.start()
        self.tick()

    def view(self, panel, other, show):
        if show and self.width() < self.BOTH_PANELS:
            other.setChecked(False)
        panel.setVisible(show)

    def resizeEvent(self, event):
        super().resizeEvent(event)
        width = event.size().width()
        self.brand.setVisible(width >= 940)
        if width < self.BOTH_PANELS and self.show_remote.isChecked():
            (self.show_remote if self.sweep else self.show_ports).setChecked(False)

    def dragEnterEvent(self, event):
        if self.load_card and not self.sweep and local_files(event):
            event.acceptProposedAction()

    def dropEvent(self, event):
        if self.load_card and not self.sweep and (paths := local_files(event)):
            event.acceptProposedAction()
            QTimer.singleShot(0, lambda: self.load_card(paths))

    def expand(self):
        if self.sweep:
            return
        if self.expanded is not None:
            self.shrink()
            return
        self.expanded = self.show_ports.isChecked(), self.show_remote.isChecked()
        self.restore.setEnabled(True)
        for obj in (self.show_ports, self.show_remote):
            obj.setChecked(False)
        self.keys.hide()
        self.showFullScreen()
        self.panel.setFocus()

    def shrink(self):
        if self.expanded is not None:
            was_ports, was_remote = self.expanded
            self.expanded = None
            self.restore.setEnabled(False)
            self.showNormal()
            self.keys.show()
            self.show_ports.setChecked(was_ports)
            self.show_remote.setChecked(was_remote)

    def restart(self, divisor=None):
        try:
            self.board.cold_boot(clock_divisor=divisor)
        except ValueError as exc:
            QMessageBox.warning(self, "Cold boot unavailable", str(exc))
        except (OSError, RuntimeError) as exc:
            self.fail(exc)
        else:
            self.mode.setText(mode_label(self.board))
            self.inputs.record(f"Cold boot · {speed_label(self.board.clock_divisor)}")
            self.tick()

    def toggle_pause(self):
        board = self.board
        if board.driver or board.error:
            return
        try:
            if board.held is None:
                if self.remote.bridge.text or not board.can_pause():
                    return
                self.inputs.stereo.stop()
                board.pause()
                self.timer.stop()
                self.active_mode = self.mode.text()
                self.mode.setText("Paused")
                self.pause.setText("Resume")
                self.keys.update_contacts({}, False)
                self.remote.bridge.show_status(None, "Paused")
                self.inputs.pages.widget(0).setEnabled(False)
                self.inputs.slider.setEnabled(False)
                self.inputs.record("Clocks paused")
                self.activity.setText("Session → Resume")
            else:
                board.resume()
                self.mode.setText(self.active_mode)
                self.pause.setText("Pause")
                self.inputs.pages.widget(0).setEnabled(True)
                self.inputs.slider.setEnabled(True)
                self.inputs.record("Clocks resumed")
                self.timer.start()
                self.tick()
        except ValueError as exc:
            if board.held is None and self.timer.isActive():
                QMessageBox.warning(self, "Pause unavailable", str(exc))
            else:
                self.fail(exc)
        except (OSError, RuntimeError) as exc:
            self.fail(exc)

    def toggle_check(self):
        checks = self.inputs.checks
        if self.sweep:
            self.finish_check(f"Stopped  ·  {len(checks.results)} of {checks.total} checked")
            return
        checks.reset()
        port, plan = checks.port.currentData(), checks.plan.currentData()
        try:
            if plan == "current":
                result = hdmi.read(self.board, port)
                if result.routed and result.rate is None:
                    checks.report("Timing unavailable. Allow the receiver to settle and check again.", True)
                else:
                    checks.add(result)
                return
            if self.remote.bridge.text:
                raise ValueError("Wait for the remote to finish typing.")
            self.inputs.stereo.stop()
            self.sweep = hdmi.Sweep(self.board, port, plan)
        except (ValueError, OSError, RuntimeError) as exc:
            checks.report(str(exc), True)
            return
        self.check_controls(True)
        self.remote.update_state(self.board, testing=True)
        self.keys.update_contacts({}, False)
        self.timer.setInterval(80)

    def check_controls(self, running):
        self.inputs.checks.busy(running)
        for obj in (self.show_ports, self.show_remote, self.model, self.open_card,
                    self.inputs.sections.button(0), self.inputs.sections.button(1)):
            if obj:
                obj.setEnabled(not running)

    def finish_check(self, warning=None):
        sweep, self.sweep = self.sweep, None
        self.check_controls(False)
        self.timer.setInterval(16)
        if warning:
            self.inputs.checks.report(warning, True)
        try:
            sweep.restore()
            self.render_board(self.board.observe())
        except (ValueError, OSError, RuntimeError) as exc:
            self.fail(exc)

    def tick(self):
        if self.sweep:
            if self.sweep.done == len(self.sweep.cases):
                self.finish_check()
                return
            try:
                result, state = self.sweep.next()
                self.render_board(state)
                self.inputs.checks.add(result)
            except (OSError, ValueError, RuntimeError) as exc:
                self.finish_check(str(exc))
            return
        try:
            self.render_board(self.board.poll())
        except (OSError, ValueError, RuntimeError) as exc:
            self.fail(exc)

    def fail(self, exc):
        self.timer.stop()
        self.inputs.stereo.stop()
        self.keys.cancel()
        self.keys.update_contacts({}, False)
        self.remote.update_state(None)
        self.panel.message("Emulation stopped", str(exc))
        self.status.setText("Stopped")
        self.inputs.setEnabled(False)
        if self.pause:
            self.pause.setEnabled(False)
            self.cold_boot.setEnabled(False)
            self.speeds.setEnabled(False)
        if self.save_card:
            self.save_card.setEnabled(False)
        self.board.error = str(exc)
        self.board.stack.close()

    def render_board(self, data):
        board = self.board
        sockets = data["sockets"]
        ports = sockets["cables"]
        active = ports.get("active")
        if not board.driver:
            if self.mixer_boot is not board.last_boot:
                self.mixer_boot = board.last_boot
                self.mixer = sx7a_mixer.History()
            if board.screen_off or board.standby:
                self.mixer.disconnect()
        self.inputs.update_state(data)
        if not self.sweep:
            self.keys.update_contacts(sockets, board.driver or "mcu" in board.tasks)
            self.remote.update_state(board, standby=board.standby, data=data)
        if self.pause:
            self.pause.setEnabled(board.can_pause() and not self.remote.bridge.text)
            ready = board.can_cold_boot()
            self.cold_boot.setEnabled(ready)
            self.speeds.menuAction().setVisible(board.standby)
            self.speeds.setEnabled(ready)
            if ready:
                for action in self.speeds.actions():
                    action.setVisible(action.data() != board.clock_divisor)
            self.cold_boot.setText("Cold boot" if ready else "Cold boot · Release buttons" if board.standby
                                   else "Cold boot · Standby required")
        if self.save_card:
            can_save = board.standby and set(board.tasks) == {"mcu"}
            if self.save_card.isEnabled() != can_save:
                self.save_card.setEnabled(can_save)
                self.save_card.setText("Save card…" if can_save else "Save card · Standby required")
        picture = (active, ports["devices"][active-1]) if active and not board.standby else None
        if picture != self.current:
            self.current = None
            self.panel.set_pattern(None)
            self.native.setChecked(False)
            if picture:
                i, word = active - 1, picture[1]
                if pixels := board.monitor.read(i, word):
                    if board.driver:
                        self.panel.present(None, None)
                    self.panel.set_pattern(pixels, signals.SOURCES[i][word].mode)
                    self.current = picture
        self.native.setEnabled(self.current is not None)
        status = "Standby" if board.standby else ""
        if board.driver:
            port = board.port
            if not status:
                locked = ports["clock"][port]
                status = f"HDMI {port+1}  ·  " + ("Signal locked" if locked else "No lock")
            if not self.current and not board.standby:
                source = ports["devices"][port]
                message = ("Waiting for signal", f"HDMI {port+1}    ·    Connecting") if source > 1 else (
                    "No signal", f"HDMI {port+1}    ·    Connect a test pattern under Ports")
                if self.panel.slate != message:
                    self.panel.message(*message)
            text = "IR and contact test" if not board.last_key else f"Last key  ·  {board.last_key}"
            if self.sweep:
                text = f"Checking {self.sweep.done} of {len(self.sweep.cases)}"
        else:
            status = status or "Waiting for display"
            text = "  ·  ".join(s.upper() for s in board.tasks)
            if not board.display and not board.standby:
                if self.panel.slate is None or self.panel.slate[0] != "Starting":
                    self.panel.message("Starting", "Waiting for the guest to start its display processor")
            elif not board.standby and not board.screen_off:
                self.render_planes()
                status = self.layers
                behind = " covers " if status in ("Black overlay", "Black primary") else "  ·  "
                if board.cover:
                    status += behind + planes.FRCX_COLORS[board.cover] + " fill"
                elif self.panel.native:
                    status = f"HDMI {active}  ·  Source pixels 1∶1"
                elif self.current:
                    status += f"{behind}HDMI {active}"
                if not self.panel.native and (pending := self.mixer.visibility.waiting):
                    status = f"Waiting for {pending}" + (" · holding graphics" if self.last is not None else "")
        if board.standby and (self.panel.slate or self.last is not None):
            self.panel.present(None, None)
            self.last = None
            self.layers = "Waiting for scanout"
        if board.screen_off and not board.standby:
            status = "Screen off"
        self.panel.blank(board.screen_off or board.standby)
        if board.demo:
            if board.standby:
                text = "Remote or TV  ·  Press Power to wake"
            elif self.last and self.last[1]:
                text = "Remote or TV  ·  Press Input" if self.last[0] else "Remote  ·  Press OK or select HDMI"
            elif self.last and self.last[0]:
                text = "Remote or TV  ·  Press Power for standby"
        self.status.setText(status)
        self.activity.setText(text)
        restyle(self.status, "on", bool(self.current))

    def render_planes(self):
        before = sx7a_mixer.sample(self.board, self.current)
        capture = self.mixer.visibility.capture(self.board, self.last)
        layers, hidden = capture if capture is not None else (None, False)
        if message := self.mixer.observe(self.board, before, layers, self.last):
            self.inputs.record(message)
        if layers is not None and (self.panel.slate or layers != self.last or hidden != self.overlay_hidden):
            visible = (layers[0], None) if hidden else layers
            self.panel.present(visible[0], self.board.cover, visible[1])
            self.overlay_hidden = hidden
            self.last = layers
            status = planes.layer_status(*visible)
            if status != self.layers:
                self.layers = status
                self.inputs.record(status)
        else:
            self.panel.set_cover(self.board.cover)

    def event(self, e):
        if e.type() == QEvent.WindowDeactivate and hasattr(self, "keys"):
            self.keys.cancel()
        return super().event(e)

    def closeEvent(self, e):
        self.timer.stop()
        self.inputs.stereo.stop()
        self.keys.cancel()
        self.remote.update_state(None)
        super().closeEvent(e)
