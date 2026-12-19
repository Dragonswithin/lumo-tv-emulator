# SPDX-License-Identifier: GPL-2.0-or-later
"""Choose the same hardware implementation for the desktop and command line."""

from dataclasses import dataclass
from pathlib import Path
from types import MappingProxyType

from . import board, demo, machine, profile


@dataclass(frozen=True)
class Backend:
    bench: type
    guest: type
    example: type | None
    programs: Path


BACKENDS = MappingProxyType({
    "sx7a": Backend(board.Bench, machine.Machine, demo.Demo, machine.PROGRAMS),
})


def for_model(model):
    if profile.MODELS.get(model.code) != model:
        raise ValueError("Select a registered hardware profile.")
    try:
        return BACKENDS[model.backend]
    except KeyError as exc:
        raise ValueError(f"No emulator backend is available for {model.title}.") from exc
