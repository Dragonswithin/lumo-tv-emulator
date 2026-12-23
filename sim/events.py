# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize observable board changes without recording the guest console or IR keys."""

from . import optical, sx7_controller, sx7a_cables as cables, sx7b_display as planes


def timestamp(board):
    """Time of observation. The C52 can lag the scaled host session clock."""
    if board.driver:
        return f"{board.elapsed_ns / 1e9:.1f}s"
    ticks = sx7_controller.clock_ticks(board.link)
    return f"C52 {ticks / sx7_controller.CLOCK_HZ:.3f}s" if ticks else "Start"


class Changes:
    """Retain only the previous hardware state. The view bounds its own history."""

    def __init__(self):
        self.previous = {}
        self.missing = set()
        self.controller = None
        self.counts = (0, 0, 0)
        self.last_boot = None

    def controller_events(self, link, data):
        """Count transitions even when a stop and release fit between UI polls."""
        if self.controller != link:
            self.controller = link
            self.counts = (0, 0, 0)
        now = (*data["power"], data["watchdog_requests"])
        delta = [(n - old) & 0xffffffff for n, old in zip(now, self.counts, strict=True)]
        self.counts = now
        messages = []
        if delta[0] or delta[1]:
            message = f"Main board · stops +{delta[0]} · releases +{delta[1]}"
            if delta[0] and (trace := data.get("power_trace")) and trace.signal:
                message += f" · last stop · {trace.edge}"
                if delta[0] == 1 and trace.startup_reset:
                    message += " · before 25 s request · see Startup timing → Last boot"
            messages.append(message)
        if delta[2]:
            messages.append(f"Watchdog request · +{delta[2]} · total {now[2]}")
        return messages

    def unanswered(self, rows):
        targets = {(bus, addr, direction) for bus, addr, writes, reads in rows
                   for direction, count in (("W", writes), ("R", reads)) if count}
        new = sorted(targets - self.missing)
        self.missing = targets
        if not new:
            return []
        details = [f"i2c-{bus} {addr:#04x} {direction}" for bus, addr, direction in new[:4]]
        if len(new) > 4:
            details.append(f"+{len(new) - 4} more")
        return ["Unanswered I²C request · " + ", ".join(details)]

    def sample(self, board, data):
        messages = []
        current = {}
        if not board.driver and self.last_boot is not board.last_boot:
            # Even an entire reset between polls must re-arm the first
            # flip, card access and receiver reports. Cables and the
            # standby processor survive a main board restart.
            self.last_boot = board.last_boot
            self.previous = {k: v for k, v in self.previous.items()
                             if k in ("mcu", "standby", "blank", "light") or isinstance(k, tuple)}
            self.missing.clear()

        def observe(key, value, on, off=None):
            current[key] = value
            if value != self.previous.get(key):
                if value:
                    messages.append(on)
                elif off and self.previous.get(key):
                    messages.append(off)

        sockets = data["sockets"]
        observe("bench", board.driver, "Bench started")
        observe("standby", board.standby, "Standby", "Main power on")
        if not board.driver:
            observe("arm", "arm" in board.tasks, "ARM started")
            observe("mcu", bool(sockets["controller_ticks"]), "C52 clock active")
            for name, title in (("display", "Display"), ("av", "AV")):
                observe(name, name in board.tasks, f"{title} MIPS started")
            if self.controller != board.link or self.counts[:2] != data["power"]:
                self.missing.clear()
            messages.extend(self.controller_events(board.link, data))
            timing = data["timing"]
            if raster := timing.raster:
                observe("raster", raster, f"Display timing · {raster.active} · total {raster.total}")
            observe("mixer", bool(timing.boundaries), "Mixer clock active")
            observe("panel", bool(timing.panel.boundaries), "Panel clock active")
            panel = data["panel"]
            observe("cover", panel.cover & 255, f"Video cover · {panel.cover_name}")
            observe("irq", bool(timing.irq.accepted), "CPU accepted IRQ 116")
            observe("masked", timing.first_flip_while_masked, "First primary flip during IRQ mask")
            messages.extend(self.unanswered(data["missing_i2c"]))
            gpu = data["graphics"]
            observe("gpu", bool(gpu["passes"]), "First GPU draw")
            for layer, count in zip(("Primary", "Overlay"), gpu["flips"], strict=True):
                observe(layer, bool(count), f"{layer} flip")
            observe("blit_rejected", bool(gpu.get("blit_rejections")), "2D command rejected")
            for stage in planes.GPU_STAGES:
                if gpu["rejected"].get(stage):
                    observe(stage, True, f"GPU rejected · {stage}")
            if io := data.get("card_io"):
                observe("read", bool(io.reads), "First eMMC read")
                observe("write", bool(io.writes), "First eMMC write")
                observe("io_error", bool(io.read_errors or io.write_errors), "eMMC error · See Storage")
            for i, reads in enumerate(data["usb_reads"], 1):
                observe(f"usb{i}", bool(reads), f"USB {i} read")
        sensor = sockets["light"]
        observe("light", sensor is not None, "Light sensor attached", "Light sensor removed")
        observe("sample", bool(sensor and sensor["samples"]), "First light sample")
        if not board.standby and (amp := sockets["amplifier"]):
            gates = ("Amplifier unmuted", "Channel 1 muted", "Channel 2 muted", "Both channels muted")
            state = "Amplifier shutdown" if amp["shutdown"] else gates[amp["blocked"]]
            observe("amp", state, state)
            if counts := amp.get("transfers"):
                observe("amp_error", bool(counts.rejected), "Amplifier transfer rejected")
        wire = sockets["cables"]
        socket = cables.SOCKETS[cables.OPTICAL].name
        for name, plug in cables.passive_plugs(wire):
            message = f'{name} · {plug or "Disconnected"}'
            if board.driver or name != socket:
                message += " · cable state only"
            observe(("socket", name), plug, message, message)
            if name == socket and plug and not board.driver:
                sent = optical.signal(data.get("optical"))
                observe("optical", sent, f"{name} · {sent}", f"{name} · No signal")
        for path in ("receiver", "converter"):
            if (report := wire.get(path)) and report.get("sampled"):
                port = report["port"]
                observe(path, (port, wire["devices"][port - 1]), f"HDMI {port} timing read")
        port = wire.get("active")
        observe("hdmi", port, f"HDMI {port} active", "HDMI inactive")
        # The converter page clears on power loss. Its reset value cannot
        # turn the screen back on while the main board is still off.
        observe("blank", board.standby or sockets["screen_off"], "Screen off", "Screen on")
        self.previous = current
        return messages
