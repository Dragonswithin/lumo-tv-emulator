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
            gpu = data["graphics"]
            observe("gpu", bool(gpu["passes"]), "First GPU draw")
            for layer, count in zip(("Primary", "Overlay"), gpu["flips"], strict=True):
                observe(layer, bool(count), f"{layer} flip")
            for stage in planes.GPU_STAGES:
                if gpu["rejected"].get(stage):
                    observe(stage, True, f"GPU rejected · {stage}")
            for i, reads in enumerate(data["usb_reads"], 1):
                observe(f"usb{i}", bool(reads), f"USB {i} read")
        sensor = sockets["light"]
        observe("light", sensor is not None, "Light sensor attached", "Light sensor removed")
        observe("sample", bool(sensor and sensor["samples"]), "First light sample")
        observe("amp", bool(sockets["amplifier"]), "Amplifier configured")
        port = sockets["cables"].get("active")
        observe("hdmi", port, f"HDMI {port} active", "HDMI inactive")
        observe("blank", sockets["screen_off"], "Screen off", "Screen on")
        self.previous = current
        return messages
