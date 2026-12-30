# SPDX-License-Identifier: GPL-2.0-or-later
"""What the reading commands of sim/commands.py return.

Each action takes the Desk of sim/assistant.py and runs in the Qt thread.
It reads the window's own last observation and picture, so an answer agrees
with what the user sees, and no board counter is sampled twice. Nothing is
taken from the guest's console, and no network address or card content is
returned. A capture can show whatever the TV shows.

state(), kind() and connections() describe a window for the changing
commands in sim/command_changes.py too.
"""

import time

from PySide6.QtCore import QBuffer, QByteArray, QIODevice

from . import commands, sx7a_cables as cables, sx7a_hdcp, sx7a_signals as signals, sx7b_display as planes
from .commands import FAILED, NOT_READY, Answer, CommandError, invalid

PNG_BYTES = 2_000_000  # A larger capture is sent as JPEG.


def kind(board):
    return "hardware bench" if board.driver else "CPU demo" if board.demo else "card"


def state(window):
    """One word for what the TV does, as the window would describe it."""
    board = window.board
    if board.error:
        return "stopped"
    if not board.driver and board.held is not None:
        return "paused"
    if window.sweep:
        return "checking"
    if board.standby:
        return "standby"
    if board.screen_off:
        return "screen-off"
    return "on" if board.display and (board.remote.ready or board.remote.failed) else "starting"


def shown(window):
    """The window's own line about the picture, such as "HDMI 1 · Signal locked"."""
    return " ".join(window.status.text().split())


def signal(port, word):
    """The values that emulator_connect accepts for this signal."""
    source = signals.SOURCES[port][word]
    return {"resolution": commands.resolution(source.mode), "refresh": float(source.rate.split()[0]),
            "color": commands.COLORS[source.color], "aspect": source.mode.aspect}


def connections(window):
    """Every socket with its device, in the words of emulator_connect."""
    board = window.board
    wire = window.inputs.observations["sockets"]["cables"]
    found = {}
    for i, (port, names) in enumerate(commands.SOCKETS.items()):
        device = board.cables.devices[i]
        if i < len(cables.HDMI) and device > 1:
            moving = bool(board.monitor.moving & (1 << i))
            found[port] = {"device": commands.PATTERNS[moving], **signal(i, device),
                           "audio": commands.AUDIO[board.cables.audio[i]],
                           "locked": bool(wire.get("clock") and wire["clock"][i]), "shown": wire.get("active") == i + 1}
        else:
            found[port] = {"device": names[device]}
        if i < sx7a_hdcp.PORTS and device > 1 and (asks := board.cables.hdcp[i]):
            found[port]["hdcp"] = commands.HDCP[asks]
            found[port]["hdcp_state"] = sx7a_hdcp.STATES[wire["hdcp"][i][1]] if "hdcp" in wire else "off"
        if i < len(cables.HDMI) and device > 1 and (form := board.cables.formats[i]):
            found[port]["format"] = commands.FORMATS[form]
        if i < len(cables.HDMI) and board.cables.cec[i]:
            found[port]["cec"] = commands.CEC_DEVICES[board.cables.cec[i]]
    if not board.driver:
        names = {choice: name for name, choice in commands.DRIVES.items()}
        names["bolt"] = "bolt"
        found.update({f"usb{i + 1}": {"device": names[choice]} for i, choice in enumerate(board.usb.selected)})
    return found


def status(desk):
    window, board, data = desk.window, desk.board, desk.window.inputs.observations
    remote = window.remote.bridge.state
    answer = {"session": desk.token, "tv": board.model.title, "runs": kind(board), "state": state(window),
              "shown": shown(window), "picture": window.panel.pictures, "input": remote["input"] or None,
              "remote": remote["status"], "clock_divisor": board.clock_divisor,
              "cores": board.cores,
              "changes_allowed": desk.level == "control", "save_folder": desk.folder is not None}
    if board.error:
        answer["error"] = board.error
    if audio := data.get("audio"):
        answer["volume"] = audio
    sensor = data["sockets"]["light"]
    answer["light"] = {"attached": sensor is not None,
                       **({"level": sensor["level"], "measured": sensor["measured"]} if sensor else {})}
    answer["network"] = {"choice": "offline"}
    if not board.driver:
        answer["network"] = {"choice": board.uplinks.mode, "adapters": {
            name: link["state"] for name, link in data["network"]["links"].items()}}
        answer["processors"] = list(board.tasks)
        answer["last_boot"] = board.last_boot is not None
    answer["connections"] = connections(window)
    return answer


def layers(window):
    """What covers what, without the pixels."""
    board, panel = window.board, window.panel
    primary, overlay = window.last or (None, None)
    source = f"hdmi{window.current[0]}" if window.current else None if panel.pattern.isNull() else "video"
    answer = {"shown": shown(window), "source": source}
    if board.driver:
        return answer
    answer.update(primary=primary is not None, overlay=overlay is not None and not window.overlay_hidden,
                  overlay_on_top=panel.direct, cover=planes.FRCX_COLORS.get(window.source_cover()),
                  flips=dict(zip(("primary", "overlay"), window.inputs.observations["graphics"]["flips"], strict=True)),
                  waiting_for=window.mixer.visibility.waiting)
    if window.scaler_unset():
        answer["scaler"] = "not set up"  # sim/sx7a_window.py. The panel stays black.
    if panel.placed and source:
        answer["source_window"] = {name: round(value, 4) for name, value in
                                   zip(("left", "top", "width", "height"), panel.placed.panel, strict=True)}
    if panel.late and source:
        answer["lines_start_late"] = True  # sim/sx7a_line_start.py
    return answer


def rejections(window):
    """Counters of work that the virtual hardware refused. A stock boot normally has a few."""
    data = window.inputs.observations
    amplifier, sensor = data["sockets"]["amplifier"], data["sockets"]["light"]
    counts = amplifier.get("transfers") if amplifier else None
    answer = {"amplifier": counts.rejected if counts else 0, "light": sensor["rejected"] if sensor else 0}
    if not window.board.driver:
        gpu = data["graphics"]
        answer.update(gpu=gpu["rejected"], blits=gpu["blit_rejections"], panel=data["panel"].rejected,
                      unanswered_i2c=[{"bus": bus, "address": f"{address:#04x}", "writes": writes, "reads": reads}
                                      for bus, address, writes, reads in data["missing_i2c"]])
    return answer


# The topics that the window shows elsewhere than in its board monitor.
VIEWS = {"layers": layers, "rejections": rejections,
         "events": lambda window: window.inputs.history.toPlainText().splitlines()}


def read_board(desk, topics, boot="live"):
    inputs, board = desk.window.inputs, desk.board
    last = None if boot == "live" or board.driver else board.last_boot
    if boot == "last-boot" and last is None:
        raise CommandError(NOT_READY, "No earlier boot was kept. The readings are saved when the main board loses "
                                      "power.")
    answer = {}
    for topic in topics:
        if topic in VIEWS:
            if last is not None:
                raise invalid(f"{topic} describes the running TV only. Read it with boot live.")
            answer[topic] = VIEWS[topic](desk.window)
        elif inputs.topic.findData(topic) < 0:
            offered = [inputs.topic.itemData(i) for i in range(inputs.topic.count())]
            raise CommandError(NOT_READY, f"The {kind(board)} has no {topic} readings. "
                                          f"It offers {', '.join([*offered, *VIEWS])}.")
        else:
            answer[topic] = inputs.readings(topic, last)
    return {"boot": boot, "topics": answer}


def encode(image, form="PNG", quality=-1):
    data = QByteArray()
    buffer = QBuffer(data)
    buffer.open(QIODevice.WriteOnly)
    if not image.save(buffer, form, quality):
        raise CommandError(FAILED, "The picture could not be encoded.")
    return bytes(data)


def picture(window, width=1920, colors=False):
    """The TV's own picture. The window's idle screen and a dark panel are not one."""
    board, panel = window.board, window.panel
    if board.standby or board.screen_off:
        raise CommandError(NOT_READY, "The TV is in standby." if board.standby else "The TV has turned its screen off.")
    if panel.slate:
        raise CommandError(NOT_READY, f"The TV shows no picture. The window says: {panel.slate[0]}.")
    return panel.capture(width, colors)


def capture(desk, width=1920, colors=False):
    image = picture(desk.window, width, colors)
    data, form = encode(image), "image/png"
    if len(data) > PNG_BYTES:
        data, form = encode(image, "JPEG", 90), "image/jpeg"
    return Answer({"picture": desk.window.panel.pictures, "width": image.width(), "height": image.height(),
                   "shown": shown(desk.window)}, data, form)


def wait(desk, condition, seconds=30, after=None, port=None):
    window, board, panel = desk.window, desk.board, desk.window.panel
    if (after is not None and condition != "new-picture") or (port is not None and condition != "hdmi"):
        raise invalid("after belongs to new-picture and port to hdmi.")
    if after is not None and after > panel.pictures:
        raise invalid(f"after is larger than the current picture number, {panel.pictures}.")
    after = panel.pictures if after is None else after
    start = changed = time.monotonic()
    last = panel.pictures
    while True:
        now = time.monotonic()
        current = state(window)
        if current in ("stopped", "paused"):
            raise CommandError(NOT_READY, board.error or "The TV is paused. The user can resume it under Session.")
        if panel.pictures != last:
            last, changed = panel.pictures, now
        active = window.inputs.observations["sockets"]["cables"].get("active")
        met = {"standby": current == "standby", "on": current in ("on", "screen-off"), "new-picture": last > after,
               "still-picture": now - changed >= board.clock_divisor,
               "hdmi": bool(active) and port in (None, f"hdmi{active}")}[condition]
        if met or now - start >= seconds:
            return {"condition": condition, "met": met, "waited_seconds": round(now - start, 1), "state": current,
                    "shown": shown(window), "picture": panel.pictures}
        desk.progress(round(now - start, 1), seconds)
        yield


ACTIONS = {"emulator_status": status, "emulator_read_board": read_board, "emulator_capture": capture,
           "emulator_wait": wait}
