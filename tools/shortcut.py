#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Add or remove the invoking user's launcher for a checkout or installed preview."""

import argparse
import os
from pathlib import Path
import tempfile

APP_ID = "org.lumotv.Emulator.Public"


def shortcut(project):
    path = str(project)
    if any(ord(c) < 32 or c == "\\" for c in path):
        raise ValueError("Choose a checkout path without control characters or backslashes")
    executable = path + "/desktop/lumo-tv-emulator"
    escaped = executable.replace("%", "%%")
    for c in ('"', '$', chr(96)):
        escaped = escaped.replace(c, "\\\\" + c)
    return f"""[Desktop Entry]
Type=Application
Version=1.0
Name=Lumo TV Emulator
Comment=Explore the virtual M60-D1 board and infrared remote
Exec="{escaped}"
Icon={path}/sim/sx7a_icon.svg
Terminal=false
Categories=System;Emulator;
Keywords=TV;HDMI;SX7A;M60-D1;
"""


def data_root():
    data = os.environ.get("XDG_DATA_HOME")
    return Path(data) if data and Path(data).is_absolute() else Path.home() / ".local/share"


def launcher(project, *, remove=False, check_only=False):
    entry = shortcut(project).encode()
    target = data_root() / "applications" / (APP_ID + ".desktop")
    if target.is_symlink() or (target.exists() and (not target.is_file() or target.read_bytes() != entry)):
        raise ValueError("A different shortcut already exists. Leaving it unchanged.")
    if check_only:
        return
    if remove:
        target.unlink(missing_ok=True)
        print("Removed the matching launcher")
        return
    if not target.exists():
        target.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=target.parent) as tmp:
            tmp.write(entry)
            tmp.flush()
            os.chmod(tmp.name, 0o644)
            os.link(tmp.name, target)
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
