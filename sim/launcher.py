# SPDX-License-Identifier: GPL-2.0-or-later
"""The local firmware library and the transition between one bench and one guest.

`Session` owns the open window, its board and the user's switch for AI
access (sim/access_menu.py), which stays the same when the board changes.
"""

from contextlib import ExitStack
from pathlib import Path

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QApplication, QCheckBox, QDialog, QFileDialog, QFrame, QInputDialog,
                               QLineEdit, QMenu, QMessageBox, QProgressBar, QProgressDialog)

from . import backends, engines, firmware, library, light, machine, network, profile, sx7a_cables as cables
from .access_menu import AccessControl
from .desktop import Window, local_files
from .sx7a_widgets import Choice, button, label, layout, restyle, speed_label


def choose_name(parent, default):
    dialog = QInputDialog(parent)
    dialog.setObjectName("files")
    dialog.setWindowTitle("Save in firmware library")
    dialog.setLabelText("Library name on this PC")
    dialog.setTextValue(default[:72])
    dialog.setOkButtonText("Save")
    try:
        if dialog.exec() == QDialog.Accepted:
            return dialog.textValue()
    finally:
        dialog.deleteLater()


def card_saved(window, target):
    box = QMessageBox(window)
    box.setWindowTitle("Card saved")
    box.setText("Open the new card as a base in Firmware. It includes all TV storage. Keep it private.")
    box.setInformativeText("Remember saves a name and location on this PC.")
    box.setStandardButtons(QMessageBox.Close)
    box.setDefaultButton(QMessageBox.Close)
    remember = box.addButton("Remember…", QMessageBox.ActionRole)
    try:
        box.exec()
        if box.clickedButton() == remember:
            name = choose_name(window, target.name)
            if name is not None:
                library.Library(window.board.model).remember(name, target, update=False)
    except (OSError, ValueError, RuntimeError) as exc:
        QMessageBox.warning(window, "Card saved, library unchanged", str(exc))
    finally:
        box.deleteLater()


class FileSlot(QFrame):
    def __init__(self, owner, *, update):
        super().__init__()
        self.owner = owner
        self.update = update
        folders = not update and len(owner.bench.model.regions) > 1
        self.problem = ""
        types = "TV updates (*.zip *.utv)" if update else "TV cards (*.img *.raw *.bin *.gz *.zip)"
        self.filters = types + ";;All files (*)"
        self.setObjectName("entry")
        box = layout(self, margins=(12, 9, 12, 12), gap=8)
        row = layout(None, True, gap=8)
        kind = "USB update" if update else "Base card"
        row.addWidget(label(kind, "section"))
        row.addWidget(label("Optional" if update else "Required for TV software", "muted"))
        row.addStretch()
        self.saved = Choice(f"Saved {kind.lower()} files", {})
        self.saved.setMinimumWidth(175)
        self.saved.setMaximumWidth(230)
        self.saved.activated.connect(self.select_saved)
        row.addWidget(self.saved)
        self.manage = button("Manage  ▾")
        self.manage.setAccessibleName(f"Manage saved {kind.lower()}")
        menu = QMenu(self.manage)
        menu.addAction("Rename…").triggered.connect(self.remember)
        self.locate_action = menu.addAction("Locate file…" if folders else "Locate…")
        self.locate_action.triggered.connect(self.locate)
        if folders:
            self.locate_folder = menu.addAction("Locate folder…")
            self.locate_folder.triggered.connect(lambda: self.locate(folder=True))
        self.forget = menu.addAction("Forget")
        self.forget.triggered.connect(self.remove)
        self.manage.setMenu(menu)
        self.manage.setToolTip("Rename, locate or forget this entry.")
        row.addWidget(self.manage)
        box.addLayout(row)
        row = layout(None, True, gap=8)
        self.path = QLineEdit()
        # Let the dialog classify file drops even over a text field.
        self.path.setAcceptDrops(False)
        self.path.setClearButtonEnabled(True)
        self.path.setAccessibleName(kind + " location")
        self.path.setPlaceholderText("Original update ZIP or .utv" if update else
                                     "Full card file or folder of regions" if folders else "Raw, gzip or ZIP card")
        self.path.textChanged.connect(self.edited)
        self.path.editingFinished.connect(self.review)
        row.addWidget(self.path, 1)
        self.browse = button("Browse  ▾" if folders else "Browse…", "folder")
        self.browse.setAccessibleName(f"Browse for {kind.lower()}")
        if folders:
            choices = QMenu(self.browse)
            choices.addAction("Card file…").triggered.connect(lambda: owner.choose(self))
            self.browse_folder = choices.addAction("Folder of card regions…")
            self.browse_folder.triggered.connect(self.choose_folder)
            self.browse.setMenu(choices)
        else:
            self.browse.clicked.connect(lambda: owner.choose(self))
        row.addWidget(self.browse)
        self.save = button("Remember…")
        self.save.setAccessibleName(f"Save {kind.lower()} to library")
        self.save.setToolTip("Remember a name and location on this PC. No copy will be made.")
        self.save.clicked.connect(self.remember)
        row.addWidget(self.save)
        box.addLayout(row)
        self.save.hide()
        self.saved.hide()
        self.manage.hide()

    def location(self):
        if not self.path.text().strip():
            return None
        return Path(self.path.text()).expanduser().absolute()

    def refresh(self, entries):
        self.saved.clear()
        matching = [entry for entry in entries if entry.update == self.update]
        kind = "updates" if self.update else "cards"
        self.saved.addItem(f"Saved {kind} ({len(matching)})", "")
        for entry in matching:
            self.saved.addItem(entry.name, entry.path)
            self.saved.setItemData(self.saved.count() - 1, entry.path, Qt.ToolTipRole)
        self.saved.setVisible(bool(matching))
        self.changed()

    def changed(self):
        try:
            path = self.location()
        except (RuntimeError, ValueError):
            path = None
        index = self.saved.findData(str(path)) if path else -1
        self.saved.setCurrentIndex(max(0, index))
        self.manage.setVisible(index > 0)
        self.save.setVisible(index < 1 and bool(path))
        self.owner.changed()

    def edited(self):
        self.problem = ""
        self.changed()

    def select_saved(self):
        self.path.setText(self.saved.currentData() or "")
        self.path.setCursorPosition(len(self.path.text()))
        self.review()

    def review(self):
        if not self.owner.loading and self.path.text().strip():
            self.owner.choose_paths([self.path.text()], from_slot=self)

    def remember(self):
        try:
            path = self.location()
            if not path:
                return
            info = firmware.inspect(path, self.owner.bench.model)
            if info.update != self.update:
                self.owner.choose_paths([path], from_slot=self)
                return
            default = self.saved.currentText() if self.saved.currentIndex() > 0 else (info.name or path.name)
            name = choose_name(self, default)
            if name is not None:
                self.owner.library.remember(name, path, update=self.update)
                self.owner.reload_library()
                self.owner.message("Saved the name and path on this PC.")
        except (OSError, ValueError, RuntimeError) as exc:
            self.owner.message(str(exc), warning=True)

    def folder_path(self):
        return QFileDialog.getExistingDirectory(self, "Choose the folder containing all card regions", "",
                                                 QFileDialog.ShowDirsOnly | QFileDialog.DontResolveSymlinks)

    def choose_folder(self):
        if path := self.folder_path():
            self.owner.choose_paths([path])

    def locate(self, *, folder=False):
        if not self.saved.currentData():
            return
        try:
            previous = library.Entry(self.saved.currentText(), self.saved.currentData(), self.update)
            if folder:
                path = self.folder_path()
            else:
                path, _ = QFileDialog.getOpenFileName(self, "Locate saved firmware", "", self.filters,
                                                      options=QFileDialog.DontResolveSymlinks)
            if not path:
                return
            entry = self.owner.library.locate(previous, path)
            self.problem = ""
            self.path.setText(entry.path)
            self.owner.reload_library()
        except (OSError, ValueError, RuntimeError) as exc:
            self.owner.message(str(exc), warning=True)

    def remove(self):
        try:
            if path := self.saved.currentData():
                self.owner.library.forget(path)
                if self.problem:
                    self.path.clear()
                self.owner.reload_library()
                self.owner.message("Removed from the library. Original files are unchanged.")
        except (OSError, ValueError) as exc:
            self.owner.message(str(exc), warning=True)


class CardDialog(QDialog):
    def __init__(self, parent, programs, paths=()):
        super().__init__(parent)
        self.bench = parent.board
        self.backend = backends.for_model(self.bench.model)
        self.library = library.Library(self.bench.model)
        self.programs = programs
        self.available = (programs / "SHA256SUMS").is_file()
        self.guest = None
        self.loading = self.cancelled = False
        self.setWindowTitle("Firmware library")
        self.setObjectName("files")
        self.setAcceptDrops(True)
        self.setMinimumWidth(575)
        self.resize(640, 465 if self.available else 405)
        box = layout(self, margins=(20, 18, 20, 18), gap=11)
        row = layout(None, True)
        row.addWidget(label("Firmware", "brand"))
        row.addStretch()
        model = self.bench.model
        row.addWidget(label(f"{model.title}   ·   {model.board}", "state"))
        box.addLayout(row)
        note = label("Drop a card or update here. The library saves only names and paths on this PC.", "muted")
        note.setWordWrap(True)
        box.addWidget(note)
        self.base = FileSlot(self, update=False)
        self.update_slot = FileSlot(self, update=True)
        self.update_slot.setVisible(bool(model.update_format))
        self.path = self.base.path
        self.browse = self.base.browse
        box.addWidget(self.base)
        box.addWidget(self.update_slot)
        options = QFrame()
        row = layout(options, True, gap=12)
        row.addWidget(label("Guest speed", "socket"))
        self.speed = Choice("Guest clock speed", {n: speed_label(n) for n in machine.CLOCK_DIVISORS})
        self.speed.setToolTip("A slower guest clock allows more host time per simulated second. "
                              "If the controller resets during startup, try 1/4× on a fresh copy.")
        self.speed.setMinimumWidth(85)
        self.speed.setCurrentIndex(self.speed.findData(2))
        row.addWidget(self.speed)
        row.addWidget(label("Network", "socket"))
        # Offline is the default for every session. The choice is never remembered.
        self.network = Choice("Guest network", network.NETWORKS)
        self.network.setToolTip("Offline keeps the guest isolated. Other choices give the booted card "
                                "internet access through this PC for this session only.")
        self.network.currentIndexChanged.connect(self.changed)
        row.addWidget(self.network)
        row.addStretch()
        self.keep = QCheckBox("Keep connected ports and light sensor")
        self.keep.setChecked(True)
        row.addWidget(self.keep)
        options.setVisible(self.available)
        box.addWidget(options)
        self.note = label("", "status")
        self.note.setTextFormat(Qt.PlainText)
        self.note.setWordWrap(True)
        self.note.setMinimumHeight(42)
        box.addWidget(self.note)
        self.meter = QProgressBar()
        self.meter.setAccessibleName("Card or USB preparation progress")
        self.meter.setTextVisible(False)
        self.meter.hide()
        box.addWidget(self.meter)
        row = layout(None, True, gap=8)
        self.example = button("Run CPU demo")
        self.example.setVisible(self.available and self.backend.example is not None)
        self.example.setToolTip("Assemble a local test card using Clang and LLVM. No TV firmware needed.")
        self.example.clicked.connect(lambda: self.load(example=True))
        row.addWidget(self.example)
        if not self.available:
            self.setup = button("CPU setup…", "help")
            self.setup.clicked.connect(self.show_setup)
            row.addWidget(self.setup)
            row.addWidget(label("Required for booting", "muted"))
        row.addStretch(1)
        self.cancel = button("Cancel" if self.available else "Close")
        self.cancel.clicked.connect(self.reject)
        row.addWidget(self.cancel)
        self.start = button("Boot card", role="boot")
        self.start.clicked.connect(self.load)
        self.start.setVisible(self.available)
        self.start.setDefault(self.available)
        row.addWidget(self.start)
        box.addLayout(row)
        self.changed()
        self.reload_library()
        if paths:
            self.choose_paths(paths)

    def show_setup(self):
        guide = QMessageBox(self)
        guide.setWindowTitle("CPU setup")
        guide.setTextFormat(Qt.PlainText)
        guide.setText("Build CPU engines to boot a card or run the demo.")
        guide.setInformativeText(engines.setup_hint())
        guide.setTextInteractionFlags(Qt.TextSelectableByMouse | Qt.TextSelectableByKeyboard)
        guide.exec()

    def reload_library(self):
        try:
            entries = self.library.entries()
            for slot in (self.base, self.update_slot):
                slot.refresh(entries)
        except (OSError, ValueError) as exc:
            self.message(str(exc), warning=True)

    def message(self, text, warning=False):
        self.note.setText(text)
        restyle(self.note, "warning", warning)

    def can_start(self):
        return (self.available and not self.loading and bool(self.base.path.text().strip())
                and not self.base.problem and not self.update_slot.problem)

    def changed(self):
        base = bool(self.base.path.text().strip())
        update = bool(self.update_slot.path.text().strip())
        self.start.setText("Boot with USB" if update else "Boot card")
        problem = self.base.problem or self.update_slot.problem
        self.start.setEnabled(self.can_start())
        self.example.setEnabled(self.available and self.backend.example is not None and not self.loading)
        online = self.network.currentData() != "offline"
        if problem:
            self.message(problem, warning=True)
        elif online and self.available:
            self.message(network.WARNING, warning=True)
        elif update and not base:
            self.message("This update needs a compatible bootable base card. Choose it above.", warning=True)
        elif not self.available:
            self.message("You can organize files now. Select Remember to save a location for later.")
        elif update:
            self.message("USB 1 will hold a read-only update. The guest decides whether to install it. "
                         "Use Save card in standby to keep the result.")
        else:
            self.message("Use trusted images without personal data. Changes are temporary unless you "
                         "save a copy in standby.")

    def choose(self, slot):
        paths, _ = QFileDialog.getOpenFileNames(self, "Choose TV files", "", slot.filters,
                                                 options=QFileDialog.DontResolveSymlinks)
        if paths:
            self.choose_paths(paths)

    def choose_paths(self, paths, *, from_slot=None):
        if self.loading:
            return
        try:
            if not 1 <= len(paths) <= 2:
                raise ValueError("Choose one base image, one update, or one of each.")
            selected = {}
            for file in paths:
                path = Path(file).expanduser().absolute()
                info = firmware.inspect(path, self.bench.model)
                slot = self.update_slot if info.update else self.base
                if slot in selected:
                    raise ValueError("Choose at most one base image and one update.")
                selected[slot] = path
            if from_slot and from_slot not in selected:
                if from_slot.saved.currentData():
                    raise ValueError("The saved item changed type. Use Locate under Manage to find the original.")
                dest = next(iter(selected))
                if dest.path.text() and dest.location() != selected[dest]:
                    raise ValueError("This belongs in the other field. Clear or replace that selection first.")
                from_slot.path.clear()
            for slot, path in selected.items():
                slot.problem = ""
                slot.path.setText(str(path))
                slot.path.setCursorPosition(len(slot.path.text()))
            self.changed()
            if not self.update_slot.path.text() and not self.base.problem:
                self.message(info.description + "  ·  Compatibility will depend on the guest.")
        except (OSError, ValueError, RuntimeError) as exc:
            if from_slot:
                missing = isinstance(exc, FileNotFoundError) and from_slot.saved.currentData()
                from_slot.problem = ("Saved location missing. Use Locate under Manage to find it."
                                     if missing else str(exc))
                self.changed()
            else:
                self.message(str(exc), warning=True)

    def dragEnterEvent(self, event):
        if not self.loading and local_files(event):
            event.acceptProposedAction()

    def dropEvent(self, event):
        if not self.loading and (paths := local_files(event)):
            event.acceptProposedAction()
            self.choose_paths(paths)

    def reject(self):
        if self.loading:
            self.cancelled = True
        else:
            super().reject()

    def progress(self, done, total, *, usb=False):
        value = done * 100 // total
        if value != self.meter.value():
            self.meter.setValue(value)
            action = "USB update drive" if usb else "disposable card"
            self.message(f"Preparing {action}  ·  {value}%")
            QApplication.processEvents()
        if self.cancelled:
            raise InterruptedError("Card copy cancelled")

    def load(self, *, example=False):
        if self.loading or not self.available:
            return
        self.loading = True
        self.cancelled = False
        self.meter.reset()
        self.meter.show()
        controls = self.base, self.update_slot, self.speed, self.network, self.keep, self.start, self.example
        for obj in controls:
            obj.setEnabled(False)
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
                if self.backend.example is None:
                    raise ValueError("No demo is available for this TV.")
                self.guest = self.backend.example(trial, **options)
            else:
                base, update = self.base.location(), self.update_slot.location()
                if not base or firmware.inspect(base, self.bench.model).update:
                    raise ValueError("Choose a compatible full card in the base card field.")
                if update and not firmware.inspect(update, self.bench.model).update:
                    raise ValueError("Choose a USB update or clear the optional update field.")
                self.guest = self.backend.guest(trial, base, update=update, **options,
                                                network_mode=self.network.currentData(),
                                                update_progress=lambda a, b: self.progress(a, b, usb=True))
            self.accept()
        except (OSError, ValueError, RuntimeError) as exc:
            if self.cancelled:
                super().reject()
            else:
                self.message(str(exc), warning=True)
        finally:
            if self.guest is None:
                trial.close()
            self.loading = False
            self.meter.hide()
            for obj in controls:
                obj.setEnabled(True)
            self.start.setEnabled(self.can_start())


class Session:
    """Own the active board. Switching modes always closes the old processes and disks."""

    def __init__(self, lifetime, board, programs=None, *, save_folder=None):
        self._programs = programs
        self.window = None
        self.access = AccessControl(self, save_folder)
        self.window = self._window(board)
        lifetime.callback(self._shutdown)

    @property
    def programs(self):
        return self._programs or backends.for_model(self.window.board.model).programs

    def _window(self, board):
        backend = backends.for_model(board.model)
        if board.driver:
            window = Window(board, load_card=self.open_card, access=self.access.button())
            window.model.activated.connect(self.change_model)
            return window
        return Window(board, save_card=self.save_card, access=self.access.button(),
                      end_session=self.end_session if backend.bench.library.is_file() else None)

    def change_model(self, index):
        old = self.window
        if not old.board.driver or old.model.itemData(index) == old.board.model.code:
            return
        scope = ExitStack()
        try:
            model = profile.resolve(old.model.itemData(index))
            backend = backends.for_model(model)
            self._replace(backend.bench(scope, model=model))
        except (OSError, ValueError, RuntimeError) as exc:
            scope.close()
            old.model.setCurrentIndex(old.model.findData(old.board.model.code))
            QMessageBox.warning(old, "Could not switch TV", str(exc))

    def _shutdown(self):
        # Commands can still hold a button here. They let go while the board exists.
        self.access.close()
        self.window.board.stack.close()

    def _replace(self, board):
        prior = self.window
        try:
            current = self._window(board)
            current.resize(prior.size())
            if board.model == prior.board.model:
                current.inputs.port.setCurrentIndex(prior.inputs.port.currentIndex())
                current.inputs.sections.button(prior.inputs.sections.checkedId()).click()
            current.show_ports.setChecked(prior.show_ports.isChecked())
            current.show_remote.setChecked(prior.show_remote.isChecked())
            current.show()
            current.raise_()
            current.activateWindow()
        except BaseException:
            board.stack.close()
            raise
        self.window = current
        prior.close()
        prior.board.stack.close()
        prior.deleteLater()

    def open_card(self, paths=()):
        bench = self.window
        if not bench.board.driver:
            return
        bench.timer.stop()
        bench.inputs.stereo.stop()
        bench.keys.cancel()
        bench.remote.update_state(None)
        dialog = CardDialog(bench, self.programs, paths)
        try:
            if dialog.exec() == QDialog.Accepted:
                self._replace(dialog.guest)
        finally:
            dialog.deleteLater()
            if self.window is bench and bench.isVisible() and not bench.board.error:
                bench.timer.start()

    def save_card(self):
        window = self.window
        guest = window.board
        if guest.driver or guest.error or not guest.standby:
            return
        path, selected = QFileDialog.getSaveFileName(
            window, "Save a new card · Keep TV images private", guest.model.code + "-copy",
            "Raw card (*.img *.raw *.bin);;Compressed card (*.img.gz)",
            options=QFileDialog.DontConfirmOverwrite | QFileDialog.DontResolveSymlinks)
        if not path:
            return
        target = Path(path)
        if not target.suffix:
            target = target.with_suffix(".img.gz" if "*.img.gz" in selected else ".img")
        try:
            self.write_card(target)
        except InterruptedError:
            return
        except (OSError, ValueError) as exc:
            QMessageBox.warning(window, "Could not save card", str(exc))
            return
        card_saved(window, target)

    def write_card(self, target, observe=None):
        """Write the standby card to a new file while the window shows the progress.

        observe gets the bytes done and in total. InterruptedError when the
        user or observe cancels. Nothing is left of an unfinished file.
        """
        window = self.window
        guest = window.board
        meter = QProgressDialog("Saving a private card copy…", "Cancel", 0, 100, window)
        meter.setWindowTitle("Save card")
        meter.setWindowModality(Qt.WindowModal)
        meter.setAutoClose(False)
        meter.setAutoReset(False)
        meter.setMinimumDuration(200)

        def report(done, total):
            if observe:
                observe(done, total)
            percent = done * 100 // total
            if percent != meter.value():
                meter.setValue(percent)
                QApplication.processEvents()
            if meter.wasCanceled() or not window.isVisible():
                raise InterruptedError("Save cancelled")

        window.timer.stop()
        try:
            guest.save_card(target, progress=report)
        finally:
            meter.hide()
            meter.deleteLater()
            if window.isVisible() and not guest.error:
                window.timer.start()

    def end_session(self):
        guest = self.window.board
        if guest.driver:
            return
        scope = ExitStack()
        try:
            ports = cables.Cables(tuple(guest.cables.devices), tuple(guest.cables.audio))
            sensor = light.light_status(guest.video) if not guest.error else None
            backend = backends.for_model(guest.model)
            bench = backend.bench(scope, ports, sensor["level"] if sensor else None, model=guest.model)
            self._replace(bench)
        except (OSError, ValueError, RuntimeError) as exc:
            scope.close()
            self.window.activity.setText(f"Could not open hardware bench. {exc}")
