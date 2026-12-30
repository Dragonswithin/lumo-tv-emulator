# SPDX-License-Identifier: GPL-2.0-or-later
"""Private ARM Linux guest check for the original virtual Bolt descriptors."""
import contextlib
import json
import os
from pathlib import Path
import re
import runpy
import select
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
CTL = Path(os.environ["CTL"])
RIG = Path(os.environ["SNAP"]) / "rig"
EVENT = struct.Struct("<iiHHi")  # guest ARM32 timeval, type, code, value


def session():
    from sim import desktop
    from sim.bolt import Bolt

    render = desktop.Window.render_board
    receiver = None

    def pump(self, data):
        nonlocal receiver
        render(self, data)
        order = CTL / "bolt.request"
        if not order.exists():
            return
        if receiver is None:
            receiver = Bolt(self.board)
        method, args, kwargs = json.loads(order.read_text())
        order.unlink()
        if method not in ("plug", "unplug", "status", "hold", "press", "release", "type",
                          "consumer", "move", "scroll", "flush"):
            raise ValueError("Unknown test action")
        getattr(receiver, method)(*args, **kwargs)
        write("bolt.reply", receiver.status())

    desktop.Window.render_board = pump
    runpy.run_path(str(RIG / "session.py"), run_name="__main__")


def write(name, value):
    temp = CTL / (name + ".tmp")
    temp.write_text(json.dumps(value))
    temp.replace(CTL / name)


def command(method, *args, **kwargs):
    path = CTL / "bolt.reply"
    write("bolt.request", [method, args, kwargs])
    deadline = time.monotonic() + 8
    while not path.exists():
        if time.monotonic() > deadline:
            raise TimeoutError(f"No receiver response for {method}")
        time.sleep(.02)
    status = json.loads(path.read_text())
    path.unlink()
    return status


def run():
    sys.path.insert(0, str(RIG))
    from guest import guest, SSH, watchdog

    def probe():
        # xHCI's USB2 root port on the M60. The minimal guest shell lacks test(1).
        text = guest("""cd /sys/bus/usb/devices/3-1 || exit
        /sbin/cat idVendor idProduct speed bMaxPower bNumInterfaces
        /sbin/toolbox ls /sys/bus/usb/drivers/usbhid/
        /sbin/toolbox ls /sys/class/hidraw
        /sbin/cat /proc/bus/input/devices""")
        blocks = [b[b.index("I: Bus="):] for b in text.split("\n\n")
                  if "I: Bus=0003 Vendor=046d Product=c548" in b]
        return text, blocks

    def plug():
        command("plug")
        deadline = time.monotonic() + 10
        while not command("status")["configured"] and time.monotonic() < deadline:
            time.sleep(.1)
        time.sleep(.75)
        text, blocks = probe()
        print("USB", " ".join(text.split("I: Bus=")[0].split()[:5]), "hidraw nodes", text.count("hidraw"))
        for block in blocks:
            print("  ".join(line for line in block.splitlines() if line.startswith(("N:", "H:", "P:"))))
        if len(blocks) < 2:
            print("Guest input handlers", guest("ls -l /dev/input/; ls /sys/bus/usb/drivers/usbhid/")[:450])
        assert re.match(r"046d\s+c548\s+12(?:\.0)?\s+98\s*mA\s+4\b", text), text[:180]
        assert set(re.findall(r"3-1:1\.([0-9])", text)) == set("0123"), text[:180]
        events = {}
        for block in blocks:
            event = re.search(r"\bevent[0-9]+\b", block)
            interface = re.search(r"/input([0-9]+)", block)
            if event and interface:
                events[int(interface.group(1))] = event.group()
        assert all(i in events for i in (0, 1, 2)), events
        assert events[0] == "event0" and events[1] == "event1" and "mouse0" in text
        return events

    @contextlib.contextmanager
    def reader(node):
        assert re.fullmatch("event[0-9]+", node)
        script = f"""exec 3</dev/input/{node} || exit 1
        echo READY
        exec /sbin/cat <&3"""
        with subprocess.Popen(SSH + [script], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, bufsize=0) as proc:
            try:
                assert select.select([proc.stdout], [], [], 7)[0] and proc.stdout.readline() == b"READY\n", node
                yield proc.stdout
            finally:
                proc.terminate()

    def expect(stream, *wanted):
        buf = bytearray()
        seen = []
        deadline = time.monotonic() + 4
        while wanted and time.monotonic() < deadline:
            if not select.select([stream], [], [], .2)[0]:
                continue
            part = stream.read(EVENT.size - len(buf))
            if not part:
                break
            buf.extend(part)
            if len(buf) == EVENT.size:
                event = EVENT.unpack(buf)[2:]
                buf.clear()
                seen.append(event)
                if event == wanted[0]:
                    wanted = wanted[1:]
        assert not wanted, (wanted, seen[-20:])

    events = plug()
    # Leave the consumer interface unopened until after keyboard and mouse.
    command("consumer", 0xe9)
    with reader(events[0]) as keyboard:
        command("press", "a")
        command("type", "B1")
        command("hold", "c")
        command("release", "c")
        expect(keyboard, (1, 30, 1), (1, 30, 0), (1, 42, 1), (1, 48, 1), (1, 2, 1), (1, 46, 1), (1, 46, 0))
        print("PASS  Keyboard tap, shifted text, hold and release through evdev")
    with reader(events[1]) as mouse:
        state = command("move", 300, -257, buttons=24)
        command("move", 0, 0, buttons=0)
        command("scroll", 60)
        command("scroll", 60)
        command("scroll", -3, raw=True)
        expect(mouse, (1, 275, 1), (1, 276, 1), (2, 0, 300), (2, 1, -257), (1, 275, 0), (1, 276, 0), (2, 8, 1), (2, 8, -3))
        print(f"PASS  Mouse X/Y, side buttons, two half-detents, multiplier flag {state['mouse_multiplier']}")
    with reader(events[2]) as consumer:
        command("consumer", 0xcd)
        expect(consumer, (1, 164, 1), (1, 164, 0))
        print("PASS  Play/Pause consumer usage")
    with reader(events[0]) as keyboard:
        command("hold", "a")
        expect(keyboard, (1, 30, 1))
        assert not command("unplug")["attached"]
    time.sleep(.4)
    assert "Vendor=046d Product=c548" not in guest("/sbin/cat /proc/bus/input/devices")
    events = plug()
    with reader(events[0]) as keyboard:
        command("press", "a")
        expect(keyboard, (1, 30, 1), (1, 30, 0))
    command("unplug")
    assert not watchdog()
    print("PASS  Unplug while held, device removal and fresh key after replug")


if __name__ == "__main__":
    verb = sys.argv.pop(1)
    if verb == "session":
        session()
    elif verb == "run":
        sys.argv.append("one")
        run()
