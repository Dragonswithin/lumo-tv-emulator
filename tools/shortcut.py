#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Add or remove the invoking user's launcher for a checkout or installed preview."""

import argparse
import os
from pathlib import Path
import tempfile

APP_ID = "org.lumotv.Emulator.Public"


def shortcut(project, *, legacy=False):
    path = str(project)
    if any(ord(c) < 32 or c == "\\" for c in path):
        raise ValueError("Choose a checkout path without control characters or backslashes")
    executable = path + "/desktop/lumo-tv-emulator"
    escaped = executable.replace("%", "%%")
    for c in ('"', '$', chr(96)):
        escaped = escaped.replace(c, "\\\\" + c)
    if legacy:
        # Recognize the previous, unedited public shortcut at this exact path.
        comment = "Explore the virtual M60-D1 board and infrared remote"
        command = f'"{escaped}"'
        keywords = "TV;HDMI;SX7A;M60-D1;"
    else:
        comment = "Explore virtual TV hardware, test inputs and run compatible firmware"
        command = f'"{escaped}" %F'
        keywords = "TV;HDMI;USB;Firmware;Remote;"
    entry = f"""[Desktop Entry]
Type=Application
Version=1.0
Name=Lumo TV Emulator
Comment={comment}
Exec={command}
Icon={path}/sim/sx7a_icon.svg
Terminal=false
Categories=System;Emulator;
Keywords={keywords}
"""
    if legacy:
        return entry
    return entry + f"""Actions=Firmware;

[Desktop Action Firmware]
Name=Open firmware library
Exec="{escaped}" --firmware
"""


def data_root():
    data = os.environ.get("XDG_DATA_HOME")
    return Path(data) if data and Path(data).is_absolute() else Path.home() / ".local/share"


def launcher(project, *, remove=False, check_only=False):
    entry = shortcut(project).encode()
    target = data_root() / "applications" / (APP_ID + ".desktop")
    if target.is_symlink() or (target.exists() and not target.is_file()):
        raise ValueError("A different shortcut already exists. Leaving it unchanged.")
    existing = target.read_bytes() if target.exists() else None
    if existing not in (None, entry, shortcut(project, legacy=True).encode()):
        raise ValueError("A different shortcut already exists. Leaving it unchanged.")
    if check_only:
        return
    if remove:
        target.unlink(missing_ok=True)
        print("Removed the matching launcher")
        return
    if existing != entry:
        target.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent, prefix=".lumo-menu-") as folder:
            tmp = Path(folder) / target.name
            tmp.write_bytes(entry)
            tmp.chmod(0o644)
            if existing is None:
                os.link(tmp, target)
            elif target.is_symlink() or target.read_bytes() != existing:
                raise ValueError("Launcher changed during installation. Leaving it unchanged.")
            else:
                os.replace(tmp, target)
    print(f"Launcher ready at {target}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["install", "uninstall"])
    args = parser.parse_args()
    try:
        launcher(Path(__file__).resolve().parents[1], remove=args.action == "uninstall")
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
