# SPDX-License-Identifier: GPL-2.0-or-later
"""Registered hardware. A firmware filename never chooses a processor or a model."""

from dataclasses import dataclass
from pathlib import Path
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

    @property
    def title(self):
        return f"{self.brand} {self.code}"

    @property
    def card_bytes(self):
        return sum(size for _, size in self.regions)


M60_D1 = Model("M60-D1", "VIZIO", "SX7A 488", "sx7a",
               (("boot0", 2 * MIB), ("boot1", 2 * MIB), ("rpmb", MIB // 2),
                ("user", 3_866_624 * 1024)), (0, 2), "utv")
MODELS = MappingProxyType({model.code: model for model in (M60_D1,)})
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
