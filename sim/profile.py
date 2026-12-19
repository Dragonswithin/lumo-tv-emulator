# SPDX-License-Identifier: GPL-2.0-or-later
"""Registered hardware. A firmware filename never chooses a processor or a model."""

from dataclasses import dataclass
from pathlib import Path
import re
from types import MappingProxyType

PROJECT = Path(__file__).resolve().parents[1]
MIB = 1 << 20


@dataclass(frozen=True)
class Model:
    code: str
    brand: str
    board: str
    backend: str
    # Physical eMMC regions in the order presented to the emulated controller.
    regions: tuple[tuple[str, int], ...]
    usb_buses: tuple[int, ...]
    update_format: str | None = None

    def __post_init__(self):
        # This key is also used for local library filenames and remote settings.
        if not re.fullmatch(r"[A-Z0-9][A-Z0-9._-]{0,63}", self.code):
            raise ValueError("Choose a short uppercase model code without spaces or slashes.")
        if (not self.regions or len(dict(self.regions)) != len(self.regions)
                or any(not label or type(size) is not int or size <= 0 for label, size in self.regions)):
            raise ValueError("A card needs uniquely named regions with positive byte sizes.")
        if (len(set(self.usb_buses)) != len(self.usb_buses)
                or any(type(bus) is not int or bus < 0 for bus in self.usb_buses)
                or self.update_format and not self.usb_buses):
            raise ValueError("Check the external USB buses and update port.")

    @property
    def title(self):
        return f"{self.brand} {self.code}"

    @property
    def card_bytes(self):
        return sum(size for _, size in self.regions)


def registry(*models):
    entries = {model.code: model for model in models}
    if len(entries) != len(models):
        raise ValueError("Give every TV profile a unique model code.")
    return MappingProxyType(entries)


M60_D1 = Model("M60-D1", "VIZIO", "SX7A 488", "sx7a",
               (("boot0", 2 * MIB), ("boot1", 2 * MIB), ("rpmb", MIB // 2),
                ("user", 3_866_624 * 1024)), (0, 2), "utv")
MODELS = registry(M60_D1)
DEFAULT = M60_D1


def resolve(code):
    try:
        return MODELS[code.upper()]
    except (AttributeError, KeyError) as exc:
        raise ValueError(f"Unknown TV model. Available models include {', '.join(MODELS)}.") from exc


def require_sx7a(model):
    if model.backend != "sx7a" or MODELS.get(model.code) != model:
        raise ValueError("The selected hardware has no compatible SX7A engine.")
    return model
