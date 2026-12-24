# SPDX-License-Identifier: GPL-2.0-or-later
"""The M60-D1 handset. Preferences live on the PC, observations come from the guest."""

import json
import re
import unicodedata

from . import sx7a_format, sx7a_signals


INPUTS = {f"hdmi{n}": f"HDMI-{n}" for n in range(1, 6)}
INPUTS.update(component="Component / AV", home="SmartCast")
APPS = {
    "prime": "Prime Video", "netflix": "Netflix", "watchfree": "WatchFree+", "disney": "Disney+",
    "hulu": "Hulu", "pluto": "Pluto TV", "vudu": "Vudu", "iheart": "iHeartRadio",
    "crackle": "Crackle", "xumo": "Xumo", "haystack": "Haystack", "redbox": "Redbox",
}
SHORTCUTS = {**INPUTS, **APPS}
PORTS = set(INPUTS) - {"home"}
DEFAULTS = {"pins": ["home", "hdmi1", "prime", "watchfree"], "names": {},
            "hidden": [], "home": "home", "channels": False,
            "apps": True, "homeInput": ""}


def preferences(raw):
    """Only shortcut identifiers, labels and switches may be saved by the web panel."""
    if not isinstance(raw, str) or len(raw) > 8192:
        raise ValueError("Invalid remote settings")
    values = json.loads(raw)
    if not isinstance(values, dict) or values.keys() != DEFAULTS.keys():
        raise ValueError("Expected M60-D1 settings")
    for key, allowed in (("hidden", PORTS), ("pins", SHORTCUTS)):
        fields = values[key]
        if (not isinstance(fields, list) or not all(type(k) is str and k in allowed for k in fields)
                or len(set(fields)) != len(fields)):
            raise ValueError("Unknown or duplicate shortcut")
    if (not isinstance(values["home"], str) or values["home"] not in SHORTCUTS
            or not isinstance(values["homeInput"], str) or values["homeInput"] not in PORTS | {""}
            or type(values["apps"]) is not bool or type(values["channels"]) is not bool
            or not isinstance(values["names"], dict)):
        raise ValueError("Invalid remote option")
    for key, name in values["names"].items():
        if (key not in SHORTCUTS or not isinstance(name, str) or not 0 < len(name) <= 24
                or name != name.strip() or any(unicodedata.category(c).startswith("C") for c in name)):
            raise ValueError("Invalid shortcut label")
    return values


def source(data):
    """Return a confirmed source and optional timing. A focused input is not a switch."""
    cables = data.get("sockets", {}).get("cables", {})
    port = cables.get("active")
    devices = cables.get("devices", ())
    if type(port) is int and 1 <= port <= 5 and port <= len(devices):
        signal = sx7a_signals.SOURCES[port - 1].get(devices[port - 1])
        if signal:
            # Describe the offered signal, never infer HDR from the EDID or socket.
            form = cables.get("formats", sx7a_format.PLAIN)[port - 1]
            return f"hdmi{port}", (f"{signal.mode.resolution} · {signal.rate} · {sx7a_format.KINDS[form] if form in sx7a_format.HDR else 'SDR'}"
                                   f" · {sx7a_signals.COLORS[signal.color]}")
    status = data.get("status", "")
    hdmi = re.fullmatch(r"(No Signal - )?HDMI-([1-5])", status)
    if hdmi:
        return "hdmi" + hdmi[2], "No signal" if hdmi[1] else ""
    if status in ("COMP", "No Signal - COMP"):
        return "component", "No signal" if status.startswith("No Signal") else ""
    if status.startswith("Setup wizard") or status.startswith("Preparing setup"):
        return "setup", ""
    return "", ""
