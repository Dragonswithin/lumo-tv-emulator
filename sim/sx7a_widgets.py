# SPDX-License-Identifier: GPL-2.0-or-later
"""Desktop controls and independent video and OSD planes for the 488 board.

`Panel` draws the TV's picture for the window. `Panel.capture` returns the
same picture alone for an assistant, and `Panel.pictures` counts its changes.
The backlight (sim/backlight.py, sim/dimming.py) changes only the window's view,
and so do the converter's picture settings (sim/picture_color.py) unless a
capture asks for them.
"""

import itertools
import math

from PySide6.QtCore import QEvent, QPointF, QRectF, QSize, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QIcon, QImage, QPainter, QPen, QPixmap, QRadialGradient
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import (QBoxLayout, QComboBox, QFrame, QHBoxLayout, QLabel, QPushButton, QSizePolicy,
                               QVBoxLayout, QWidget)

from . import dimming, picture_color, profile, sx7_display, sx7a_keypad as keys, sx7a_line_start, sx7b_display as planes


MINT = "#68e4c1"
TEXT = "#e8eff5"
DIM = "#95a5b6"
WARN = "#ffab83"
GLYPHS = {
    "help": '<circle cx="12" cy="12" r="9"/><path d="M9 9a3 3 0 1 1 4.5 2.6Q12 12.4 12 14m0 2.8v.2"/>',
    "folder": '<path d="M2 7a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2Z"/>',
    "tv": '<rect x="2" y="4" width="20" height="14" rx="3"/><path d="M8 21h8 M7 9v4m5-5v6m5-5v4"/>',
    "power": '<path d="M12 3v9 M6.3 6.1a8.5 8.5 0 1 0 11.4 0"/>',
    "input": '<path d="M9 4h10q2 0 2 2v12q0 2-2 2H9 M2 12h13 M10 7l5 5-5 5"/>',
    "quiet": '<path d="M3 9h4l6-5v16l-6-5H3z M17 9a5 5 0 0 1 0 6"/>',
    "loud": '<path d="M2 9h4l6-5v16l-6-5H2z M16 9a5 5 0 0 1 0 6 M19 6a9 9 0 0 1 0 12"/>',
    "play": '<path fill="currentColor" d="M6 4.5q0-1.4 1.3-.65l12 7.4q1.2.75 0 1.5l-12 7.4Q6 20.9 6 19.5Z"/>',
    "stop": '<rect x="5" y="5" width="14" height="14" fill="currentColor" rx="2"/>',
    "remote": '<rect x="6" y="2" width="12" height="20" rx="4"/><circle cx="12" cy="9" r="3"/><path d="M10 16h4"/>',
    "ports": '<path d="M3 5v6l4 4h10l4-4V5H3ZM8 10h8M7 19h10"/>',
    "events": '<path d="M3 6h2m4 0h12M3 12h2m4 0h12M3 18h2m4 0h12"/>',
    "clock": '<circle cx="12" cy="12" r="9"/><path d="M12 6v6l4 2"/>',
    "hold": '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="4"/>',
    "expand": '<path d="M4 10V4h6m4 0h6v6m0 4v6h-6m-4 0H4v-6"/>',
    "collapse": '<path d="M10 4v6H4m16 0h-6V4m0 16v-6h6M4 14h6v6"/>',
    "assistant": '<path d="M11 4l1.9 5.1L18 11l-5.1 1.9L11 18l-1.9-5.1L4 11l5.1-1.9ZM18.5 15.5v5M16 18h5"/>',
}


def icon(name, color=TEXT):
    art = (f'<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"'
           f' fill="none" stroke="{color}" stroke-width="1.8" stroke-linecap="round"'
           f' stroke-linejoin="round">{GLYPHS[name]}</svg>').replace("currentColor", color)
    target = QPixmap(64, 64)
    target.fill(Qt.transparent)
    with QPainter(target) as painter:
        QSvgRenderer(art.encode()).render(painter)
    return QIcon(target)


def label(text="", role=""):
    result = QLabel(text)
    result.setTextFormat(Qt.PlainText)
    if role:
        result.setObjectName(role)
    return result


def frame(name):
    obj = QFrame()
    obj.setObjectName(name)
    return obj


def speed_label(divisor):
    return "1×" if divisor == 1 else f"1/{divisor}×"


def layout(parent, horizontal=False, *, margins=(0, 0, 0, 0), gap=0):
    box = (QHBoxLayout if horizontal else QVBoxLayout)(parent)
    box.setContentsMargins(*margins)
    box.setSpacing(gap)
    return box


def restyle(widget, key, value):
    if widget.property(key) != value:
        widget.setProperty(key, value)
        widget.style().unpolish(widget)
        widget.style().polish(widget)
        widget.update()


def button(text, name=None, *, color=TEXT, role=""):
    obj = QPushButton(text)
    if name:
        obj.setIcon(icon(name, color))
        obj.setIconSize(QSize(18, 18))
    if role:
        obj.setObjectName(role)
    obj.setCursor(Qt.PointingHandCursor)
    obj.setAutoRepeat(False)
    return obj


class Choice(QComboBox):
    """Avoid changing a connector merely by scrolling down the port list."""

    def __init__(self, name, items):
        super().__init__()
        self.setAccessibleName(name)
        self.setCursor(Qt.PointingHandCursor)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
        for key, title in items.items():
            self.addItem(title, key)

    def wheelEvent(self, event):
        event.ignore()

    def paintEvent(self, event):
        super().paintEvent(event)
        with QPainter(self) as p:
            p.setRenderHint(QPainter.Antialiasing)
            p.setPen(QPen(QColor(DIM if self.isEnabled() else "#536171"), 1.7,
                          Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
            x, y = self.width() - 17, self.height() / 2
            p.drawPolyline([QPointF(x - 4, y - 2), QPointF(x, y + 2), QPointF(x + 4, y - 2)])


class Elided(QLabel):
    def __init__(self, text=""):
        super().__init__(text)
        self.setTextFormat(Qt.PlainText)
        self.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Preferred)

    def paintEvent(self, event):
        text = self.fontMetrics().elidedText(self.text(), Qt.ElideRight, self.width())
        with QPainter(self) as painter:
            painter.setPen(self.palette().windowText().color())
            painter.drawText(self.rect(), Qt.AlignVCenter | Qt.AlignLeft, text)


class Panel(QWidget):
    """Display the selected source under the guest OSD or inspect native samples."""

    expand = Signal()
    navigate = Signal(str)
    DIRECTION = {Qt.Key_Up: "up", Qt.Key_Down: "down", Qt.Key_Left: "left", Qt.Key_Right: "right",
                 Qt.Key_Return: "ok", Qt.Key_Enter: "ok"}

    def __init__(self, model=profile.DEFAULT):
        super().__init__()
        self.setMinimumSize(360, 203)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        self.setFocusPolicy(Qt.StrongFocus)
        self.setAccessibleName("Emulated TV display")
        self.setToolTip("Click to use the arrow keys and Enter as a remote. Double-click to expand.")
        self.image = QImage()
        self.factor = 1
        self.weak = QImage()  # self.image as graphics() returns it with another factor
        self.direct = False
        self.pattern = QImage()
        self.colors = picture_color.Colors()
        self.misread = picture_color.Colors()  # for a wrong color format, below the settings
        self.recolored = {}  # self.pattern as source() returns it, without and with the settings
        self.placed = None
        self.late = ()
        self.aspect = 16 / 9
        self.native = False
        self.drag = None
        self.pan = QPointF()
        self.color = None
        self.slate = None
        self.screen_off = False
        self.dark = 0  # opacity of the backlight's shade, sim/backlight.py
        self.dimming = None  # sim/dimming.py while the LED zones follow the picture
        self.hdr = False
        self.meter = QTimer(self, interval=dimming.INTERVAL, singleShot=True)
        self.meter.timeout.connect(self.measure)
        self.pictures = 0
        self.message("Ready to start", f"{model.title}    ·    {model.board}")

    def changed(self):
        """Count what a viewer could notice, unlike a repaint for a resize or a drag."""
        self.pictures += 1
        if self.dimming and not self.meter.isActive():
            self.meter.start()
        self.update()

    def message(self, title, detail):
        self.set_pattern(None)
        self.image = QImage()
        self.overlay = QImage()
        self.color = None
        self.slate = title, detail
        self.screen_off = False
        self.changed()

    def blank(self, off):
        if self.screen_off != off:
            self.screen_off = off
            self.changed()

    def shade(self, dark, zones=False, hdr=False):
        """Dim the view as the backlight would, with `zones` also by picture content.

        The TV's picture and `pictures` stay as they are.
        """
        self.hdr = hdr
        if self.dark != dark:
            self.dark = dark
            self.update()
        if zones != bool(self.dimming):
            self.dimming = dimming.Dimming() if zones else None
            if zones:
                self.measure()
            self.update()

    def measure(self):
        """Move the LED zones one step toward the present picture. Repeat until they settle."""
        if not self.dimming or self.slate or self.screen_off:
            return
        settled = self.dimming.step(dimming.reduce(self.capture(480, colors=True)), self.hdr)
        self.update()
        if not settled:
            self.meter.start()

    def set_colors(self, settings):
        """Show the source with the converter's picture settings. None shows it as it is."""
        if self.colors.set(settings):
            self.recolored = {}
            if self.dimming and not self.meter.isActive():
                self.meter.start()
            self.update()

    def set_misread(self, wrong):
        """Show the source as the converter does if it takes YCbCr for RGB. Captures have it too."""
        if self.misread.set(None, wrong):
            self.recolored = {}
            self.changed()

    def source(self, colors=True):
        if colors not in self.recolored:
            image = self.misread.apply(self.pattern)
            self.recolored[colors] = self.colors.apply(image) if colors else image
        return self.recolored[colors]

    def set_factor(self, factor):
        """How strong the converter shows its graphics layer (board_counters.layer_factor)."""
        if self.factor != factor:
            self.factor = factor
            self.weak = QImage()
            if not self.direct:
                self.changed()

    def graphics(self):
        """The primary with the converter's factor. On the direct path the main chip adds it without one.

        A factor above 1 would clip on a TV and changes nothing here.
        """
        if self.direct or self.factor >= 1 or self.image.isNull():
            return self.image
        if self.weak.isNull():
            self.weak = self.image.convertToFormat(QImage.Format_ARGB32_Premultiplied)
            with QPainter(self.weak) as p:
                p.setCompositionMode(QPainter.CompositionMode_SourceAtop)
                p.fillRect(self.weak.rect(), QColor.fromRgbF(0, 0, 0, 1 - self.factor))
        return self.weak

    def set_cover(self, color):
        if self.color != color:
            self.color = color
            self.changed()

    def set_pattern(self, data, mode=None):
        self.changed()
        self.recolored = {}
        if data is None:
            self.pattern = QImage()
            self.inspect(False)
        else:
            w, h = mode.image_width, mode.height
            self.pattern = QImage(data, w, h, w * 4, QImage.Format_RGB32).copy()
            x, y = map(int, mode.aspect.split(":"))
            self.aspect = x / y
            self.inspect(self.native)

    def set_frame(self, data, width, height):
        """Show one decoded frame as the source picture. Its pixels count as
        square until place() has the guest's own window."""
        self.pattern = QImage(data, width, height, width * 4, QImage.Format_RGB32).copy()
        self.recolored = {}
        self.aspect = width / height
        self.changed()

    def place(self, window):
        """Set the guest's scaler window (sim/sx7a_window.py). None restores the aspect fit."""
        if self.placed != window:
            self.placed = window
            self.changed()

    def start_late(self, pieces):
        """Show only these parts of the source (sim/sx7a_line_start.py). Empty shows it whole."""
        if self.late != pieces:
            self.late = pieces
            self.changed()

    def update_target(self, data, mode):
        """Replace complete rows without interrupting a native-view drag."""
        offset, size = mode.target_band
        if (self.pattern.width() != mode.image_width or self.pattern.height() != mode.height
                or self.pattern.bytesPerLine() != mode.image_width * 4 or len(data) != size):
            raise ValueError("Unexpected target dimensions")
        self.pattern.bits()[offset:offset + size] = data
        self.recolored = {}
        self.changed()

    def inspect(self, active):
        self.native = active and not self.pattern.isNull()
        self.pan = QPointF()
        self.drag = None
        self.setCursor(Qt.OpenHandCursor if self.native else Qt.ArrowCursor)
        self.update()

    def source_rect(self):
        # One source sample per physical desktop pixel, even under a
        # non-integer desktop scaling factor. Keep small sources centered.
        scale = self.devicePixelRatioF()
        w, h = self.pattern.width(), self.pattern.height()
        x, y = self.width() * scale - w, self.height() * scale - h
        left = max(x, min(0, x / 2 + self.pan.x() * scale)) if x < 0 else x / 2
        top = max(y, min(0, y / 2 + self.pan.y() * scale)) if y < 0 else y / 2
        return QRectF(round(left) / scale, round(top) / scale, w / scale, h / scale)

    def mousePressEvent(self, event):
        if self.native and event.button() == Qt.LeftButton:
            self.drag = event.position()
            self.setCursor(Qt.ClosedHandCursor)
            return
        super().mousePressEvent(event)

    def keyPressEvent(self, event):
        # Match the remote wheel without taking arrows from a combo, slider,
        # text field or the web view. One physical press sends one IR request.
        if (self.hasFocus() and event.modifiers() in (Qt.NoModifier, Qt.KeypadModifier)
                and (command := self.DIRECTION.get(event.key()))):
            if not event.isAutoRepeat():
                self.navigate.emit(command)
            event.accept()
            return
        super().keyPressEvent(event)

    def mouseMoveEvent(self, event):
        if self.drag is not None:
            self.pan += event.position() - self.drag
            self.drag = event.position()
            self.pan = self.source_rect().center() - QRectF(self.rect()).center()
            self.update()
            return
        super().mouseMoveEvent(event)

    def mouseReleaseEvent(self, event):
        if self.drag is not None and event.button() == Qt.LeftButton:
            self.drag = None
            self.setCursor(Qt.OpenHandCursor)
            return
        super().mouseReleaseEvent(event)

    @staticmethod
    def layer(pixels, secondary=False):
        if pixels is None:
            return QImage()
        if secondary and len(pixels) == planes.STARTUP_BYTES:
            w, h = planes.STARTUP_SIZE
        elif secondary and len(pixels) == planes.HD_BYTES:
            w, h = planes.HD_SIZE
        elif len(pixels) == sx7_display.SIZE:
            w, h = sx7_display.WIDTH, sx7_display.HEIGHT
        else:
            raise ValueError("Unexpected scanout dimensions")
        return QImage(pixels, w, h, w * 4, QImage.Format_ARGB32).copy()

    def present(self, pixels, color, overlay=None, *, direct=False):
        """Show a stable pair of planes. sx7b_display.layer_status explains their order."""
        self.slate = None
        self.direct = direct
        self.color = color
        self.image = self.layer(pixels)
        self.weak = QImage()
        self.overlay = self.layer(overlay, secondary=True)
        self.changed()

    def mouseDoubleClickEvent(self, event):
        if event.button() == Qt.LeftButton:
            self.expand.emit()

    def paintEvent(self, event):
        with QPainter(self) as p:
            if self.screen_off:
                p.fillRect(self.rect(), Qt.black)
                return
            p.fillRect(self.rect(), QColor("#05080c") if self.slate else Qt.black)
            if self.slate:
                self.draw_slate(p)
            elif self.native and not self.color and not self.pattern.isNull():
                p.drawImage(self.source_rect(), self.source(False))
            else:
                self.draw_picture(p, self.width(), self.height(), self.source())
                if self.dimming:
                    self.dimming.draw(p, self.picture_rect(self.width(), self.height()))
                p.fillRect(self.rect(), QColor.fromRgbF(0, 0, 0, self.dark))

    def capture(self, width, colors=False):
        """The TV's own 16:9 picture, regardless of the window's size, the 1:1 view and the backlight.

        `colors` adds the converter's picture settings if the window shows them.
        """
        image = QImage(width, round(width * 9 / 16), QImage.Format_RGB32)
        image.fill(Qt.black)
        with QPainter(image) as p:
            self.draw_picture(p, image.width(), image.height(), self.source(colors))
        return image

    @staticmethod
    def picture_rect(width, height):
        """The largest 16:9 area of this size."""
        w = min(width, height * 16 / 9)
        h = w * 9 / 16
        return QRectF((width - w) / 2, (height - h) / 2, w, h)

    def draw_picture(self, p, width, height, image):
        """Compose the source `image` and both graphics layers in picture_rect()."""
        rect = self.picture_rect(width, height)
        w, h = rect.width(), rect.height()
        if self.color:
            p.fillRect(rect, QColor(self.color))
        elif not self.pattern.isNull():
            # The panel scaler and overscan are independent of the
            # guest's 1920 x 1080 graphics canvas. Until the guest
            # programs the scaler, use a reference aspect fit.
            source = QRectF(self.pattern.rect())
            if self.placed:
                (left, top, wide, high), (x, y, pw, ph) = self.placed.source, self.placed.panel
                source = QRectF(left * source.width(), top * source.height(),
                                wide * source.width(), high * source.height())
                target = QRectF(rect.x() + x * w, rect.y() + y * h, pw * w, ph * h)
            else:
                pw = min(w, h * self.aspect)
                ph = pw / self.aspect
                target = QRectF((width - pw) / 2, (height - ph) / 2, pw, ph)
            p.save()
            p.setClipRect(rect)
            if self.placed and self.placed.bands:
                self.draw_bands(p, target, source, image)
            else:
                self.draw_source(p, target, source, image)
            p.restore()
        order = (self.draw_primary, self.draw_overlay)
        for draw in order if self.direct else reversed(order):
            draw(p, rect)

    def draw_bands(self, p, target, source, image):
        """Draw an uneven stretch piece by piece, in whole pixels so that no seam shows."""
        for first, share, left, width in self.placed.bands:
            x, end = (round(target.x() + at * target.width()) for at in (left, left + width))
            self.draw_source(p, QRectF(x, target.y(), end - x, target.height()),
                             QRectF(source.x() + first * source.width(), source.y(),
                                    share * source.width(), source.height()), image)

    def draw_source(self, p, target, source, image):
        """Scale the source, or what late lines leave of it, into the scaler's window."""
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        if not self.late:
            p.drawImage(target, image, source)
            return
        size = (self.pattern.width(), self.pattern.height()) * 2
        def area(part):
            # Whole columns have to stay whole. Qt mixes in the next one
            # for the smallest fraction, which shows when one is stretched.
            return QRectF(*(round(share * full, 6) for share, full in zip(part, size, strict=True)))
        p.save()
        p.setClipRect(target)
        p.fillRect(target, QColor(sx7a_line_start.ZERO))
        p.translate(target.topLeft())
        p.scale(target.width() / source.width(), target.height() / source.height())
        p.translate(-source.topLeft())
        for part, shown in self.late:
            if part is None:
                p.fillRect(area(shown), Qt.black)
            else:
                p.drawImage(area(shown), image, area(part))
        p.restore()

    def draw_primary(self, p, rect):
        if not self.image.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform)
            p.drawImage(rect, self.graphics())

    def draw_overlay(self, p, rect):
        if self.overlay.isNull():
            return
        target = rect
        if self.overlay.width() == planes.STARTUP_SIZE[0]:
            # The startup layer occupies the centered 960 × 540
            # area of the 3840 × 2160 panel timing.
            target = QRectF(0, 0, rect.width() / 4, rect.height() / 4)
            target.moveCenter(rect.center())
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        p.drawImage(target, self.overlay)

    def draw_slate(self, p):
        # A quiet alignment grid and a small color-bar emblem distinguish
        # the host's idle screen from a black frame submitted by the guest.
        w, h = self.width(), self.height()
        center = QPointF(w / 2, h / 2)
        gradient = QRadialGradient(center, max(w, h) * .63)
        gradient.setColorAt(0, QColor("#13272e"))
        gradient.setColorAt(.67, QColor("#0b141c"))
        gradient.setColorAt(1, QColor("#080e16"))
        p.fillRect(self.rect(), gradient)
        p.setRenderHint(QPainter.Antialiasing)
        p.translate(center)
        step = max(28, min(w / 22, h / 12))
        p.setPen(QColor(133, 200, 215, 13))
        for i in range(-math.ceil(w / step), math.ceil(w / step)):
            p.drawLine(QPointF(i * step, -h / 2), QPointF(i * step, h / 2))
        for i in range(-math.ceil(h / step), math.ceil(h / step)):
            p.drawLine(QPointF(-w / 2, i * step), QPointF(w / 2, i * step))
        p.setPen(QPen(QColor("#405766"), 1.3))
        for x in (-w / 2 + 26, w / 2 - 26):
            for y in (-h / 2 + 26, h / 2 - 26):
                p.drawLine(QPointF(x - 6, y), QPointF(x + 6, y))
                p.drawLine(QPointF(x, y - 6), QPointF(x, y + 6))
        p.setPen(QColor(138, 204, 215, 23))
        for r in (.40 * h, .41 * h):
            p.drawEllipse(QPointF(), r, r)
        scale = min(1.2, max(.8, h / 475))
        p.scale(scale, scale)
        p.setPen(Qt.NoPen)
        colors = ("#e1eaf0", "#f9d385", "#68e4c1", "#5cbedb", "#8499ed", "#b494dc", "#f28b82")
        for i, color in enumerate(colors):
            p.setBrush(QColor(color))
            p.drawRoundedRect(QRectF(-68 + i * 20, -80, 16, 60), 4, 4)
        for text, y, size, color, weight in ((self.slate[0], 15, 25, TEXT, QFont.DemiBold),
                                               (self.slate[1], 50, 14, "#a8bac6", QFont.Normal)):
            font = QFont(self.font())
            font.setPixelSize(size)
            font.setWeight(weight)
            p.setFont(font)
            p.setPen(QColor(color))
            p.drawText(QRectF(-w / (2 * scale), y - 20, w / scale, 40), Qt.AlignCenter, text)


class Hold(QPushButton):
    """Indicate observed controller time. The firmware alone acts on a hold."""

    def __init__(self):
        super().__init__(icon("hold"), "Hold")
        self.setIconSize(QSize(18, 18))
        self.setCursor(Qt.PointingHandCursor)
        self.setObjectName("hold")
        self.setAccessibleName("Press and hold selected combination")
        self.fraction = 0

    def elapsed(self, ms, mask):
        target = {keys.INPUT | keys.UP: 6000, keys.INPUT | keys.DOWN: 11000}.get(mask)
        fraction = min(1, ms / target) if target and self.isDown() else 0
        if fraction != self.fraction:
            self.fraction = fraction
            self.update()

    def paintEvent(self, event):
        super().paintEvent(event)
        if self.fraction:
            with QPainter(self) as p:
                color = WARN if self.property("warning") else MINT
                p.fillRect(7, self.height() - 6, int((self.width() - 14) * self.fraction), 3, QColor(color))


class KeyStrip(QFrame):
    """Momentary contacts. A chord is one mask sent in a single packet."""

    send = Signal(bytes)

    def __init__(self, *, driver=False, demo=False):
        super().__init__()
        self.driver = driver
        self.demo = demo
        self.setObjectName("keyStrip")
        self.mask = 0
        self.live = False
        self.down = {}
        self.hold_timer = QTimer(self, interval=keys.HEARTBEAT_MS)
        self.hold_timer.timeout.connect(self.repeat)
        root = layout(self, True, margins=(16, 12, 16, 14), gap=16)
        left, right = QWidget(), QWidget()
        root.addWidget(left, 10)
        line = QFrame()
        line.setObjectName("divider")
        line.setFixedWidth(1)
        self.divider = line
        root.addWidget(line)
        root.addWidget(right, 10)
        title = layout(left, gap=8)
        caption = layout(None, True)
        caption.addWidget(label("TV buttons", "section"))
        caption.addStretch()
        self.timer_label = label("Press or hold", "muted")
        caption.addWidget(self.timer_label)
        title.addLayout(caption)
        row = layout(None, True, gap=7)
        title.addLayout(row)
        self.buttons = {}
        for mask, name, glyph in ((keys.POWER, "Power", "power"), (keys.INPUT, "Input", "input"),
                                  (keys.DOWN, "Vol −", "quiet"), (keys.UP, "Vol +", "loud")):
            obj = button(name, glyph, color=MINT if mask == keys.POWER else TEXT, role="key")
            obj.setAccessibleName(keys.BUTTONS[mask])
            obj.setMinimumWidth(0)
            obj.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
            obj.setToolTip(keys.BUTTONS[mask] + " on the virtual TV. Press and hold for a long press.")
            self.wire(obj, mask)
            self.buttons[mask] = obj
            row.addWidget(obj)
        self.buttons[keys.INPUT].setToolTip("Cycle HDMI inputs." if driver else
                                           "Show color bars after OK." if demo else
                                           "Tap for inputs. Holding Input can reopen setup.")
        combo = layout(right, gap=8)
        captions = layout(None, True)
        captions.addWidget(label("Hold together", "section"))
        captions.addStretch()
        self.hint = label("", "muted")
        captions.addWidget(self.hint)
        combo.addLayout(captions)
        actions = layout(None, True, gap=8)
        combo.addLayout(actions)
        names = {keys.POWER: "Power", keys.INPUT: "Input", keys.UP: "Vol up", keys.DOWN: "Vol down"}
        chords = {keys.INPUT | keys.UP: "Input + Vol up", keys.INPUT | keys.DOWN: "Input + Vol down"}
        for size in (2, 3, 4):
            for members in itertools.combinations(keys.BUTTONS, size):
                chords.setdefault(sum(members), " + ".join(names[i] for i in members))
        self.chord = Choice("Hold buttons together", chords)
        self.chord.view().setMinimumWidth(308)
        self.chord.setObjectName("chord")
        self.chord.setSizePolicy(QSizePolicy.Ignored, QSizePolicy.Fixed)
        self.chord.currentIndexChanged.connect(self.combination)
        self.hold = Hold()
        self.wire(self.hold, None)
        actions.addWidget(self.chord, 1)
        actions.addWidget(self.hold)
        self.combination()
        self.update_contacts({}, False)

    def resizeEvent(self, event):
        # Keep the contact names and the chosen combination readable beside
        # both side panels. Neither the inputs nor their wiring change.
        stacked = event.size().width() < 680
        direction = QBoxLayout.TopToBottom if stacked else QBoxLayout.LeftToRight
        box = self.layout()
        if box.direction() != direction:
            self.divider.setVisible(not stacked)
            box.setDirection(direction)
            box.setSpacing(9 if stacked else 16)
            self.updateGeometry()
        super().resizeEvent(event)

    def combination(self):
        mask = self.chord.currentData()
        reset = mask == keys.INPUT | keys.DOWN
        if self.driver or self.demo:
            reset = False
            text = "ADC test"
            detail = "Closes both contacts. Setup actions require a guest OS."
        elif reset:
            text = "Factory reset  ·  ~11 s"
            detail = "Hold for about 11 TV seconds to erase setup in this disposable session only."
        elif mask == keys.INPUT | keys.UP:
            text = "Skip setup  ·  ~6 s"
            detail = "Hold on the setup screen for about 6 TV seconds. The firmware decides when to exit."
        else:
            text = "Manual hold"
            detail = ("Sends the selected contacts together. Buttons on the same resistor ladder "
                      "can register as a single press.")
        self.chord.setToolTip(self.chord.currentText() + "\n" + detail)
        self.hold.setToolTip(detail)
        self.hint.setText(text)
        restyle(self.hint, "warning", reset)
        restyle(self.hold, "warning", reset)

    def wire(self, obj, mask):
        obj.setFocusPolicy(Qt.NoFocus)
        obj.pressed.connect(lambda: self.press(obj, mask if mask is not None else self.chord.currentData()))
        obj.released.connect(lambda: self.release(obj))

    def press(self, obj, mask):
        if not self.live:
            return
        self.down[obj] = mask
        self.chord.setEnabled(False)
        self.dispatch()
        self.hold_timer.start()

    def dispatch(self):
        mask = 0
        for pressed in self.down.values():
            mask |= pressed
        self.mask = mask
        self.send.emit(keys.packet(mask))
        if not mask:
            self.hold_timer.stop()
            self.chord.setEnabled(True)
            self.hold.elapsed(0, 0)
        self.highlight(mask)

    def release(self, obj):
        if self.down.pop(obj, None) is not None:
            self.dispatch()

    def repeat(self):
        if self.live and self.down and all(btn.isDown() for btn in self.down):
            self.send.emit(keys.packet(self.mask))
        else:
            self.cancel()

    def cancel(self):
        if self.mask:
            self.send.emit(keys.CANCEL)
        self.hold_timer.stop()
        for obj in self.down:
            obj.setDown(False)
        self.down.clear()
        self.mask = 0
        self.hold.elapsed(0, 0)
        self.chord.setEnabled(True)
        self.highlight(0)

    def highlight(self, pressed):
        for mask, obj in self.buttons.items():
            restyle(obj, "held", bool(mask & pressed))

    def update_contacts(self, data, available):
        self.live = available
        if not available:
            self.cancel()
        for obj in (*self.buttons.values(), self.hold):
            obj.setEnabled(available)
        self.chord.setEnabled(not self.mask)
        active = data.get("contacts", 0) if available else 0
        self.highlight(self.mask or active)
        self.hold.elapsed(data.get("held_ms", 0), active)
        self.timer_label.setText(f'{data["held_ms"] / 1000:.1f} s held' if active else "Press or hold")

    def event(self, event):
        if event.type() in (QEvent.WindowDeactivate, QEvent.Hide) and hasattr(self, "down"):
            self.cancel()
        return super().event(event)
