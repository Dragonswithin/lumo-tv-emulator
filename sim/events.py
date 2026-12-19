# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize observable board changes without recording the guest console or IR keys."""

from . import sx7b_display as planes


class Changes:
    """Retain only the previous hardware state. The view bounds its own history."""

    def __init__(self):
        self.previous = {}

    def sample(self, board, data):
        messages = []
        current = {}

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
            observe("watchdog", bool(data["watchdog_requests"]), "Watchdog request")
            timing = data["timing"]
            observe("mixer", bool(timing.boundaries), "Mixer clock active")
            observe("panel", bool(timing.panel.boundaries), "Panel clock active")
            panel = data["panel"]
            observe("cover", panel.cover & 255, f"Video cover · {panel.cover_name}")
            observe("irq", bool(timing.irq.accepted), "CPU accepted IRQ 116")
            observe("masked", timing.first_flip_while_masked, "First primary flip during IRQ mask")
            observe("i2c", bool(data["missing_i2c"]), "Unanswered I²C request")
            gpu = data["graphics"]
            observe("gpu", bool(gpu["passes"]), "First GPU draw")
            for layer, count in zip(("Primary", "Overlay"), gpu["flips"], strict=True):
                observe(layer, bool(count), f"{layer} flip")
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
