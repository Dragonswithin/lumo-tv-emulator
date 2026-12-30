# SPDX-License-Identifier: GPL-2.0-or-later
"""The Qt window: panel picture, physical contacts, handset and session menu.

`Window` polls one board on a timer, composes its layers for the panel
and forwards remote and front keys. The virtual ports and board readings
beside the picture are in sim/sx7a_inputs.py. The control for AI access in
the header belongs to sim/access_menu.py, which outlives a window.
"""

from pathlib import Path

from PySide6.QtCore import QEvent, QTimer
from PySide6.QtGui import QIcon, QShortcut
from PySide6.QtWidgets import QApplication, QMainWindow, QMenu, QMessageBox, QWidget

from . import backlight, board_counters, hdmi, network, profile, sx7a_line_start as line_start, sx7a_hdcp, sx7a_mixer, sx7a_window
from .machine import CLOCK_DIVISORS
from .sound import Switch
from . import sx7a_cables, sx7a_signals as signals, sx7b_display as planes
from .sx7a_inputs import Inputs
from .sx7a_web import WebRemote
from .sx7a_widgets import Choice, KeyStrip, Panel, button, frame, label, layout, restyle, speed_label

TITLE = "Lumo TV Emulator"
APP_ID = "org.lumotv.Emulator.Public"


def mode_label(board):
    mode = "Hardware bench" if board.driver else f"Local card  ·  {network.NETWORKS[board.uplinks.mode]}"
    if board.demo:
        mode = "CPU demo"
    if board.clock_divisor != 1:
        mode += f"  ·  1/{board.clock_divisor} speed"
    if board.cores == "tv":
        mode += "  ·  TV's ARM speed"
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


class Window(QMainWindow):
    BOTH_PANELS = 1150

    def __init__(self, board, *, load_card=None, end_session=None, save_card=None, access=None):
        super().__init__()
        self.board = board
        self.access = access
        self.current = self.publication = self.frame = None
        self.mixer = sx7a_mixer.History()
        self.mixer_boot = None
        self.overlay_hidden = False
        self.graphics_off = False  # by the panel converter
        self.backlight = self.colors = None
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
        header.addWidget(self.model)
        self.mode = label(mode_label(board), "state")
        restyle(self.mode, "on", True)
        self.open_card = None
        self.pause = None
        self.cold_boot = None
        self.save_card = None
        self.end_session = None
        self.session_menu = None
        self.sound = None
        self.lit = self.tinted = None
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
            self.sound = Switch(menu.addAction("TV sound"), lambda text: self.inputs.record(text))
            self.lit = menu.addAction("Panel backlight")
            self.lit.setCheckable(True)
            self.lit.setChecked(True)
            self.lit.setToolTip("Dim the view as the TV's backlight would. Clear to see the picture at full light.")
            self.lit.toggled.connect(self.show_backlight)
            self.tinted = menu.addAction("Picture settings")
            self.tinted.setCheckable(True)
            self.tinted.setChecked(True)
            self.tinted.setToolTip("Apply the TV's own picture settings, such as contrast, color and white balance. "
                                   "Clear to see the source as it is.")
            self.tinted.toggled.connect(self.show_colors)
            self.paced = menu.addAction("ARM cores at the TV's speed")
            self.paced.setCheckable(True)
            self.paced.setChecked(board.cores == "tv")
            self.paced.setToolTip("Slow programs down to about the speed of a real TV, to judge how smooth they are. "
                                  "Clear to run them as fast as this computer can.")
            self.paced.toggled.connect(self.limit_cores)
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
        if access:
            header.addWidget(access)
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
        narrow = width < 940
        self.brand.setVisible(not narrow)
        self.model.setFixedWidth(146 if narrow else 170)
        if self.access:
            self.access.compact(narrow)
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

    def limit_cores(self, on):
        self.board.limit_cores("tv" if on else "full")
        self.mode.setText(mode_label(self.board))
        self.inputs.record("ARM cores at the TV's speed" if on else "ARM cores at full speed")

    def restart(self, divisor=None):
        try:
            self.cold_start(divisor)
        except ValueError as exc:
            QMessageBox.warning(self, "Cold boot unavailable", str(exc))

    def cold_start(self, divisor=None):
        """Restart every processor. False when that stopped the emulation.
        ValueError leaves the TV in standby as it was."""
        try:
            self.board.cold_boot(clock_divisor=divisor)
        except (OSError, RuntimeError) as exc:
            self.fail(exc)
            return False
        self.mode.setText(mode_label(self.board))
        self.inputs.record(f"Cold boot · {speed_label(self.board.clock_divisor)}")
        self.tick()
        return True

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
            data = self.board.poll()
            self.render_board(data)
            if self.sound:
                self.sound.poll(self.board, data)
        except (OSError, ValueError, RuntimeError) as exc:
            self.fail(exc)

    def fail(self, exc):
        self.timer.stop()
        self.inputs.stereo.stop()
        self.inputs.recording.stop()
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
        if self.sound:
            self.sound.stop()
        self.board.error = str(exc)
        self.board.stack.close()

    def reset_scanout(self):
        # A stop and release may fit in one poll. The new board may
        # already use the same HDMI port and an incomplete graphics page.
        # Never hold pixels, visibility or a native view from the old boot.
        self.mixer_boot = self.board.last_boot
        self.mixer = sx7a_mixer.History()
        self.overlay_hidden = False
        self.graphics_off = False  # by the panel converter
        self.current = self.publication = self.last = self.frame = None
        self.layers = "Waiting for scanout"
        self.native.setChecked(False)
        self.panel.set_pattern(None)
        self.panel.present(None, None)

    def render_source(self, picture):
        # A frame can change without a new lock or a new source format.
        # Keep the last complete frame during a write, never across locks.
        monitor = self.board.monitor
        status = monitor.status() if picture else None
        if self.current and (picture != self.current or
                             (status is not None and status[:2] != self.publication[:2])):
            self.current = self.publication = None
            self.panel.set_pattern(None)
            self.native.setChecked(False)
        if not status or not status[0] or status == self.publication or self.board.screen_off:
            return
        i, word = picture[0] - 1, picture[1]
        mode = signals.SOURCES[i][word].mode
        # Within a generator lock only the rows swept by the target
        # can change, even after missed pictures or a return to still.
        refresh = self.current is not None and not self.panel.pattern.isNull()
        pixels = monitor.read(i, word, expected=status, target_only=refresh)
        if pixels is None:
            return
        if refresh:
            self.panel.update_target(pixels, mode)
        else:
            if self.board.driver:
                self.panel.present(None, None)
            self.panel.set_pattern(pixels, mode)
        self.current, self.publication = picture, status

    def render_frame(self):
        """Draw the guest's decoded video where an HDMI source would be."""
        if self.current or not self.board.display or self.board.standby or self.board.screen_off:
            self.frame = None  # render_source or the slate owns the picture now
            return
        frame = self.board.picture.read(self.frame)
        if frame is None:
            return
        self.frame, width, height, pixels = frame
        if width:
            self.panel.set_frame(pixels, width, height)
        elif not self.panel.pattern.isNull():
            self.panel.set_pattern(None)

    def scaler_window(self):
        """The guest's scaler window for the source or frame now in the panel. HDMI 5 does not pass the scaler."""
        if self.panel.pattern.isNull() or self.board.driver or self.current and not self.main_source():
            return None
        if self.current:
            mode = signals.SOURCES[self.current[0] - 1][self.current[1]].mode
            return sx7a_window.read(self.board.bus, (mode.width, mode.height), self.board.video)
        return sx7a_window.read(self.board.bus, self.panel.pattern.size().toTuple(), self.board.video)

    def main_source(self):
        """Whether a guest shows HDMI 1 to 4, which pass its display processor. HDMI 5 does not."""
        return self.current is not None and self.current[0] < 5 and not self.board.driver

    def mixed_source(self):
        """Whether the display processor's mixer holds the picture: HDMI 1 to 4 or decoded video."""
        return bool(self.main_source() or self.frame and not self.current and not self.board.driver)

    def scaler_unset(self):
        """Whether a guest shows a picture without having set up its scaler. What a TV shows then is not known."""
        if self.board.demo or not self.mixed_source():
            return False
        return not self.panel.pattern.isNull() and sx7a_window.unset(self.board.bus, self.board.video)

    def hdcp_waits(self):
        """Whether the source sends no picture because the TV has not answered its request for copy protection."""
        port = self.current[0] - 1 if self.main_source() else sx7a_hdcp.PORTS
        return port < sx7a_hdcp.PORTS and sx7a_hdcp.waiting(self.board.video, port, self.board.cables.hdcp[port])

    def late_source(self):
        """What the panel still shows of a source whose lines start too late."""
        if not self.main_source():
            return ()
        mode = signals.SOURCES[self.current[0] - 1][self.current[1]].mode
        return line_start.pieces(line_start.read(self.board.bus, mode.width), mode.width, mode.height)

    def source_cover(self):
        """The color that covers the source, by the guest's converter or display processor, or black without a picture."""
        if self.board.cover or not self.mixed_source():
            return self.board.cover
        black = sx7a_window.covered(self.board.bus) or self.scaler_unset() or self.hdcp_waits()
        return sx7a_window.FILL if black else None

    def show_source(self):
        """Place the source under the graphics. Report bars that a viewer could take for an emulator fault."""
        self.panel.place(self.scaler_window())
        late = () if self.source_cover() else self.late_source()
        if late and not self.panel.late:
            self.inputs.record(f"HDMI {self.current[0]} · Green bars as on the TV · 4:4:4 without Game Low Latency")
        self.panel.start_late(late)

    def show_backlight(self):
        follow = self.backlight and self.lit and self.lit.isChecked()
        if follow:
            self.panel.shade(backlight.shade(self.backlight.light), backlight.zoned(self.backlight), self.backlight.hdr)
        else:
            self.panel.shade(0)

    def show_colors(self):
        self.panel.set_colors(self.colors if self.tinted and self.tinted.isChecked() else None)

    def render_board(self, data):
        board = self.board
        sockets = data["sockets"]
        ports = sockets["cables"]
        active = ports.get("active")
        if not board.driver:
            if self.mixer_boot is not board.last_boot:
                self.reset_scanout()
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
        self.render_source(picture)
        if not board.driver:
            self.render_frame()
        self.show_source()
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
                if self.scaler_unset():
                    status = "No picture  ·  The TV software has not set up its scaler"
                elif self.hdcp_waits():
                    status = f"No picture  ·  HDMI {active} waits for the TV's {sx7a_hdcp.KINDS[self.board.cables.hdcp[active - 1]]} answer"
                elif cover := self.source_cover():
                    status += behind + planes.FRCX_COLORS[cover] + " fill"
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
        elif board.main_lost and not board.standby:
            line = data.get("converter_line")
            status = f"No main signal  ·  {line.fault}" if line and line.wrong else "No main signal"
        self.panel.blank(board.screen_off or board.standby)
        self.backlight = data.get("backlight")
        self.show_backlight()
        self.colors = data.get("colors")
        self.show_colors()
        formats = data.get("color_format")
        self.panel.set_misread(bool(formats and formats.misread))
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
        direct = planes.direct_path(self.board.bus)
        self.panel.set_factor(board_counters.layer_factor(self.board.video))
        # The panel converter can leave out all graphics, whatever the guest's mixer does.
        osd = board_counters.converter_osd(self.board.video)
        dropped = osd is not None and osd.plane is False
        # HDMI 5 bypasses the main chip. Losing the main link has the
        # same effect on graphics. Layer 2 still arrives at the converter.
        bypassed = self.board.main_lost or sx7a_cables.converter_input(self.board.video)
        if self.board.main_lost and layers is None:
            # A pending page must not leave an old overlay over the black fill.
            layers, direct = self.last, self.panel.direct
        hidden = hidden or bypassed
        dropped = dropped or bypassed and direct
        if layers is not None and (self.panel.slate or layers != self.last or hidden != self.overlay_hidden
                                   or direct != self.panel.direct or dropped != self.graphics_off):
            visible = (None, None) if dropped else (layers[0], None) if hidden else layers
            self.graphics_off = dropped
            self.panel.present(visible[0], self.source_cover(), visible[1], direct=direct)
            self.overlay_hidden = hidden
            self.last = layers
            status = planes.layer_status(*visible, direct=direct)
            if status != self.layers:
                self.layers = status
                self.inputs.record(status)
        else:
            self.panel.set_cover(self.source_cover())

    def event(self, e):
        if e.type() == QEvent.WindowDeactivate and hasattr(self, "keys"):
            self.keys.cancel()
        return super().event(e)

    def closeEvent(self, e):
        self.timer.stop()
        self.inputs.stereo.stop()
        self.inputs.recording.stop()
        if self.sound:
            self.sound.stop()
        self.keys.cancel()
        self.remote.update_state(None)
        super().closeEvent(e)
