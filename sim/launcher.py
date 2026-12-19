# SPDX-License-Identifier: GPL-2.0-or-later
"""Transition from the hardware bench to one isolated CPU guest."""

from contextlib import ExitStack
from pathlib import Path

from PySide6.QtWidgets import QApplication, QCheckBox, QDialog, QFileDialog, QLineEdit, QProgressBar

from . import demo, light, machine, sx7a_cables as cables
from .desktop import Window
from .sx7a_widgets import Choice, button, label, layout, restyle


class CardDialog(QDialog):
    def __init__(self, parent, programs):
        super().__init__(parent)
        self.bench = parent.board
        self.programs = programs
        self.guest = None
        self.loading = self.cancelled = False
        heading = f"Boot the {self.bench.model.code}"
        self.setWindowTitle(heading)
        self.setObjectName("files")
        self.setMinimumWidth(490)
        box = layout(self, margins=(20, 20, 20, 20), gap=11)
        box.addWidget(label(heading, "brand"))
        note = label("Run the CPU demo without TV files or choose a trusted, nonpersonal card. "
                     "The TV stays offline. Closing the window discards the working copy.", "muted")
        note.setWordWrap(True)
        box.addWidget(note)
        row = layout(None, True, gap=8)
        self.path = QLineEdit()
        self.path.setPlaceholderText("Raw, gzip or ZIP card")
        self.path.setAccessibleName("Virtual card file")
        row.addWidget(self.path, 1)
        self.browse = button("Browse…", "folder")
        self.browse.clicked.connect(self.choose)
        row.addWidget(self.browse)
        box.addLayout(row)
        row = layout(None, True, gap=12)
        row.addWidget(label("Guest clock speed", "socket"), 1)
        self.speed = Choice("Guest clock speed", {n: "1×" if n == 1 else f"1/{n}×" for n in machine.CLOCK_DIVISORS})
        self.speed.setMinimumWidth(115)
        self.speed.setCurrentIndex(self.speed.findData(2))
        row.addWidget(self.speed)
        box.addLayout(row)
        self.keep = QCheckBox("Keep connected ports and light sensor")
        self.keep.setChecked(True)
        box.addWidget(self.keep)
        self.note = label("Use a full virtual disk. TV update packages cannot boot directly.", "status")
        self.note.setWordWrap(True)
        box.addWidget(self.note)
        self.meter = QProgressBar()
        self.meter.setAccessibleName("Card copy progress")
        self.meter.setTextVisible(False)
        self.meter.hide()
        box.addWidget(self.meter)
        row = layout(None, True, gap=8)
        self.example = button("Run CPU demo")
        self.example.setToolTip("Assemble a local test card using Clang and LLVM. No TV firmware needed.")
        self.example.clicked.connect(lambda: self.load(example=True))
        row.addWidget(self.example)
        row.addStretch(1)
        self.cancel = button("Cancel")
        self.cancel.clicked.connect(self.reject)
        row.addWidget(self.cancel)
        self.start = button("Boot card", role="boot")
        self.start.clicked.connect(self.load)
        self.start.setDefault(True)
        self.start.setEnabled(False)
        self.path.textChanged.connect(lambda path: self.start.setEnabled(bool(path.strip()) and not self.loading))
        row.addWidget(self.start)
        box.addLayout(row)

    def choose(self):
        name, _ = QFileDialog.getOpenFileName(self, "Choose a virtual TV card", "",
                                               "TV cards (*.img *.raw *.gz *.zip);;All files (*)",
                                               options=QFileDialog.DontResolveSymlinks)
        if name:
            self.path.setText(name)

    def reject(self):
        if self.loading:
            self.cancelled = True
        else:
            super().reject()

    def progress(self, done, total):
        value = done * 100 // total
        if value != self.meter.value():
            self.meter.setValue(value)
            self.note.setText(f"Preparing disposable copy  ·  {value}%")
            QApplication.processEvents()
        if self.cancelled:
            raise InterruptedError("Card copy cancelled")

    def load(self, *, example=False):
        if self.loading:
            return
        self.loading = True
        self.cancelled = False
        self.meter.reset()
        self.meter.show()
        controls = self.path, self.browse, self.speed, self.keep, self.start, self.example
        for obj in controls:
            obj.setEnabled(False)
        restyle(self.note, "warning", False)
        trial = ExitStack()
        try:
            ports = level = None
            if self.keep.isChecked():
                ports = cables.Cables(tuple(self.bench.cables.devices), tuple(self.bench.cables.audio))
                if sensor := light.light_status(self.bench.video):
                    level = sensor["level"]
            options = dict(connections=ports, level=level, programs=self.programs, model=self.bench.model,
                           clock_divisor=self.speed.currentData(), copy_progress=self.progress)
            if example:
                self.guest = demo.Demo(trial, **options)
            else:
                self.guest = machine.Machine(trial, Path(self.path.text()).expanduser(), **options)
            self.accept()
        except (OSError, ValueError, RuntimeError) as exc:
            if self.cancelled:
                super().reject()
            else:
                self.note.setText(str(exc))
                restyle(self.note, "warning", True)
        finally:
            if self.guest is None:
                trial.close()
            self.loading = False
            self.meter.hide()
            for obj in controls:
                obj.setEnabled(True)
            self.start.setEnabled(bool(self.path.text().strip()))


class Session:
    """The guest owns its own ExitStack, including processors started on wake."""

    def __init__(self, lifetime, board, programs=machine.PROGRAMS):
        self.lifetime = lifetime
        self.programs = programs
        can_boot = board.driver and (programs / "SHA256SUMS").is_file()
        self.window = Window(board, load_card=self.open_card if can_boot else None)

    def open_card(self):
        bench = self.window
        bench.timer.stop()
        bench.keys.cancel()
        bench.remote.update_state(None)
        dialog = CardDialog(bench, self.programs)
        try:
            if dialog.exec() != QDialog.Accepted:
                return
            guest = dialog.guest
            self.lifetime.callback(guest.stack.close)
            self.window = Window(guest)
            self.window.resize(bench.size())
            self.window.show_ports.setChecked(bench.show_ports.isChecked())
            self.window.show_remote.setChecked(bench.show_remote.isChecked())
            self.window.show()
            self.window.raise_()
            self.window.activateWindow()
            bench.close()
            bench.board.stack.close()
            bench.deleteLater()
        finally:
            dialog.deleteLater()
            if self.window is bench and bench.isVisible():
                bench.timer.start()
