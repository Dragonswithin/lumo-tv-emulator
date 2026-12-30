# SPDX-License-Identifier: GPL-2.0-or-later
"""Private lab entry points for the USB movie trial. See check-sideways.sh."""

from contextlib import ExitStack
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.sideways_clips import CLIPS, generate

HERE = Path(__file__).resolve().parent
CTL = Path(os.environ["CTL"])
RIG = Path(os.environ["SNAP"]) / "rig"


def fixtures(names):
    if set(names) - {c.name for c in CLIPS}:
        raise ValueError("Unknown clip name")
    paths = []
    for clip in CLIPS:
        if clip.number > 1 and names and clip.name not in names:
            continue
        path = Path(clip.name + ".mp4")
        generate(clip, path)
        if clip.number == 1:
            # The same samples with the correction removed. Player must show these sideways.
            subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-n", "-display_rotation", "0",
                            "-i", str(path), "-map", "0", "-c", "copy", "turned.mp4"], check=True)
            paths.append("turned.mp4")
            if names and clip.name not in names:
                continue
        paths.append(path.name)
    (CTL / "movies").write_text(json.dumps(paths))


def session(paths):
    from sim import desktop, usb, usb_media
    init = usb.Ports.__init__
    render = desktop.Window.render_board

    def with_movies(self, stack, *args, **kwargs):
        init(self, stack, *args, **kwargs)
        with ExitStack() as resources:
            members = []
            for i, name in enumerate(paths):
                movie = resources.enter_context(open(name, "rb"))
                members.append((f"{i:02}.mp4", f"CLIP{i:04}MP4".encode(), os.fstat(movie.fileno()).st_size, movie))
            self.drives["sample0"] = usb_media._drive(stack, "Phone videos", members)
        self.selected[0] = usb.SAMPLE

    usb.Ports.__init__ = with_movies

    from tools.sideways_panel import read
    import numpy as np

    def record(self, data):
        render(self, data)
        if data.get("readback") and (CTL / "sample-reads").exists():
            (CTL / "sample-reads").unlink()
            pending = CTL / "picture-reads.tmp"
            pending.write_text(json.dumps(data["readback"]))
            pending.replace(CTL / "picture-reads")
        panel = self.panel
        if panel.pictures == getattr(self, "_last_chart", None):
            return
        self._last_chart = panel.pictures
        seen = None
        if not panel.screen_off and not panel.slate:
            image = panel.capture(640)
            # Qt RGB32 stores little-endian BGRX on the lab machines.
            pixels = np.frombuffer(image.constBits(), np.uint8).reshape(360, 640, 4)
            seen = read(pixels[:, :, 2::-1])
        print(json.dumps([time.monotonic_ns(), seen]), file=journal, flush=True)

    desktop.Window.render_board = record
    with (CTL / "panel").open("x") as journal:
        runpy.run_path(str(RIG / "session.py"), run_name="__main__")


def wait(fn, what, limit=12):
    until = time.monotonic() + limit
    while time.monotonic() < until:
        if value := fn():
            return value
        time.sleep(.10)
    raise RuntimeError(f"Timed out waiting for {what}")


def run(paths):
    sys.path.insert(0, str(RIG))
    from guest import base, guest, watchdog
    from tools.sideways_panel import Trial

    def ask(order, **fields):
        lines = [json.loads(line) for line in base(order=order, **fields).splitlines()]
        if not lines or lines[-1].get("done") != order:
            raise RuntimeError(f"Base refused {order}")
        return lines[0].get(order, lines[0])

    def key(name):
        ask("press", key=name)

    def select(name, target):
        key(name)
        wait(lambda: ask("focus")["opens"] == target, target)

    def open_usb():
        # A fresh lab installation can start in the phone setup menu.
        key("exit")
        wait(lambda: ask("state").get("foreground"), "the input")
        ticket = ask("app", id="lumoplayer")["ticket"]
        wait(lambda: ask("state").get("shortcut") == {"ticket": ticket, "ready": True}, "Apps")
        ask("app", id="lumoplayer", ticket=ticket)
        wait(lambda: ask("focus")["opens"] == "source-jellyfin", "Lumo Player")
        for target in ("source-immich", "source-music", "source-usb"):
            select("right", target)
        select("ok", "row.0")
        if not any(line.split()[1:3] == ["/dev/lumo-player-media/0", "vfat"] and
                   "ro" in line.split()[3].split(",") for line in guest("/sbin/cat /proc/mounts").splitlines()):
            raise RuntimeError("No read-only FAT drive")
        select("right", "row.1")  # Videos
        select("ok", "row.0")

    def snapshot():
        path = CTL / "picture-reads"
        path.unlink(missing_ok=True)
        (CTL / "sample-reads").touch()
        wait(path.exists, "readback sample")
        return json.loads(path.read_text())

    def trial(clip):
        profile = os.environ.get("LUMO_READBACK") == "1"
        if profile:
            before = snapshot()
        start = time.monotonic_ns()
        seek = None
        key("ok")
        choice = wait(lambda: (f if (f := ask("focus"))["opens"] in ("play", "back", "silent") else None),
                      "video title")
        refused = choice["opens"] == "back"
        if not refused:
            key("ok")
            active = False
            deadline = time.monotonic() + 32
            while time.monotonic() < deadline:
                state = ask("transport")
                if state["state"] == "idle":
                    if active or ask("focus")["notice"]:
                        break
                else:
                    active = True
                    if seek is None and state["state"] == "plays" and state["position_ms"] >= 1850:
                        seek = time.monotonic_ns()
                        ask("transport", action="seek", id=state["id"], position_ms=1000)
                time.sleep(.10)
            else:
                raise RuntimeError(f"Playback did not finish for {clip.name}")
            wait(lambda: ask("focus")["page"] == "player", "return to Player")
        time.sleep(.45)  # include the return transition even after a refusal
        end = time.monotonic_ns()
        result = Trial(clip)
        for line in (CTL / "panel").read_text().splitlines():
            stamp, seen = json.loads(line)
            if not start <= stamp <= end:
                continue
            if seek and stamp >= seek:
                result.seek()
                seek = None
            result.accept(seen, stamp)
        if profile:
            from sim import readback
            after = snapshot()
            pictures = [p for p in after["pictures"] if p["number"] > before["decoded"]]
            decoded = after["decoded"] - before["decoded"]
            missed = [p for p in pictures if p["result"] == "MISSED"]
            uncertain = sum(p["result"] == "uncertain" for p in pictures)
            print(f"{clip.name}  {decoded} decoded, {len(pictures)} with uncached reads, "
                  f"{len(missed)} over {readback.LIMIT} ms, {uncertain} uncertain")
            if pictures:
                worst = max(pictures, key=lambda p: p["high_ms"])
                for p in missed or [worst]:
                    print("  " + readback.describe(dict(after, pictures=[p]))[1])
            if decoded > 1023 or after["dropped"] != before["dropped"]:
                raise RuntimeError("Incomplete readback history")
        return result, refused

    open_usb()
    good = True
    for i, path in enumerate(paths):
        if i:
            select("right", f"row.{i}")
        name = Path(path).stem
        clip = CLIPS[1] if name == "turned" else next(c for c in CLIPS if c.name == name)
        result, refused = trial(clip)
        verdict = "REFUSED" if refused else "PASS" if result.ok else "FAIL"
        print(f"{name}  {verdict}  {result.line()}", flush=True)
        if i == 0:
            if not result.ok:
                raise RuntimeError("Upright control failed")
        elif i == 1:
            if (result.turns != {90} or not result.jumped or not result.ended
                    or set(result.faults) != {"turned"}):
                raise RuntimeError("Expected only a clockwise turn on the negative control")
        else:
            good &= result.ok
        select("back", f"row.{i}")
    key("exit")
    if watchdog():
        raise RuntimeError("Guest watchdog fired")
    return 0 if good else 1


if __name__ == "__main__":
    verb = sys.argv.pop(1)
    if verb == "generate":
        fixtures(sys.argv[1:])
    else:
        sys.argv[0] = str(RIG / "session.py")
        paths = json.loads((CTL / "movies").read_text())
        if verb == "session":
            session(paths)
        elif verb == "run":
            sys.argv.append("one")
            try:
                sys.exit(run(paths))
            except RuntimeError as error:
                print(f"Guest check stopped at {error}", file=sys.stderr)
                sys.exit(2)
