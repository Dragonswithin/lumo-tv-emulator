# SPDX-License-Identifier: GPL-2.0-or-later
"""What the changing commands of sim/commands.py do.

Each action takes the Desk of sim/assistant.py, runs in the Qt thread and
calls the method behind the matching control of the window: the remote's
Bridge, the front buttons' KeyStrip.send, the port, USB and light controls
of Inputs, Window.cold_start and Session.write_card. So a command and its
button leave the same board, and the window shows the change. Each one is
also written to the window's event list, never with key names or text.

A command is refused while the window would not offer it either: when the
TV is stopped or paused, during an HDMI check, or while the user has a
dialog or menu open.
"""

import time

from PySide6.QtWidgets import QApplication

from . import access, commands, light, sx7a_cables as cables, sx7a_format, sx7a_hdcp, sx7a_keypad as contacts
from . import sx7a_remote as infrared
from .command_reads import connections, encode, kind, picture, state
from .commands import BUSY, FAILED, FORBIDDEN, NOT_READY, CommandError, invalid

POWER_SECONDS = 20
PRESS_SECONDS = 10  # for a remote that is still busy with another key


def usable(action):
    """Refuse a change that the window's own controls would not offer now."""
    def run(desk, **arguments):
        window, board = desk.window, desk.board
        if board.error:
            raise CommandError(NOT_READY, f"The TV has stopped: {board.error} The user has to start another session.")
        if state(window) == "paused":
            raise CommandError(NOT_READY, "The TV is paused. The user can resume it under Session.")
        if window.sweep:
            raise CommandError(BUSY, "An HDMI check is running in the window. Wait until it ends.")
        if QApplication.activeModalWidget() or QApplication.activePopupWidget():
            raise CommandError(BUSY, "The user has a dialog or menu open in the emulator window.")
        return action(desk, **arguments)
    return run


def outcome(desk, **values):
    return {**values, "state": state(desk.window), "picture": desk.window.panel.pictures}


def problem(exc):
    """A message without the path that an OSError can carry."""
    return exc.strerror if isinstance(exc, OSError) and exc.strerror else str(exc)


def press(desk, name, hold=False):
    """Send one key as the on-screen remote does and wait until the TV's receiver has it."""
    bridge, remote, board = desk.window.remote.bridge, desk.board.remote, desk.board
    patience = time.monotonic() + PRESS_SECONDS + (4 + 6 * hold) * board.clock_divisor
    while bridge.text or not bridge.key(name, hold):  # never cut off what the user types
        if bridge.wake and name not in bridge.wake_buttons:
            raise CommandError(NOT_READY, "This key does not wake the TV from standby. "
                                          "Use power, home, link or an app key.")
        # Just after a power-off the remote is away until the controller has settled.
        if bridge.remote is None and not board.standby:
            raise CommandError(NOT_READY, f"The remote is not ready. The window says: {bridge.state['status']}.")
        if time.monotonic() > patience:
            raise CommandError(BUSY, f"The remote is still busy. The window says: {bridge.state['status']}.")
        yield
    yield from transmitted(desk, remote.transmitted + len(remote.queue), power=board.standby or name == "power")


def transmitted(desk, target, *, power=False):
    """Wait until the receiver has confirmed this many keys. A key that
    switches the power can lose its confirmation, so the switch counts too."""
    remote, board, bridge = desk.board.remote, desk.board, desk.window.remote.bridge
    standby = board.standby
    while remote.transmitted < target:
        if power and board.standby != standby:
            return
        if remote.failed:
            raise CommandError(FAILED, "The TV's infrared receiver did not answer. The key may have arrived.")
        if not remote.queue and not bridge.text:
            raise CommandError(FAILED, "The TV changed its state or the user pressed another key first.")
        yield


def press_keys(desk, keys=None, text=None, hold=False):
    if (keys is None) == (text is None):
        raise invalid("Give either keys or text.")
    if hold and (text is not None or len(keys) != 1):
        raise invalid("hold takes exactly one key.")
    bridge, remote, panel = desk.window.remote.bridge, desk.board.remote, desk.window.panel
    if bridge.text:
        raise CommandError(BUSY, "The user is typing on the remote.")
    before, seen = remote.transmitted, panel.pictures
    if text is not None:
        if unknown := sorted({c for c in text if c not in infrared.CHARACTERS}):
            raise invalid(f"text can only have printable ASCII characters, not {unknown[0]!r}.")
        if not bridge.edit(text):
            raise CommandError(NOT_READY, f"The remote cannot type now. The window says: {bridge.state['status']}.")
        desk.record(f"{len(text)} typed characters")
        try:
            for _ in transmitted(desk, before + len(remote.queue) + len(text)):
                desk.progress(remote.transmitted - before, len(text))
                yield
        except CommandError as error:
            raise CommandError(error.code, f"At most {remote.transmitted - before} of {len(text)} characters were "
                                           f"transmitted. {error}") from error
        finally:
            if desk.alive:
                bridge.cancel()
        return {**outcome(desk, transmitted=len(text)), "picture": seen}
    for sent, key in enumerate(keys):
        seen = panel.pictures
        try:
            yield from press(desk, commands.KEYS[key], hold)
        except CommandError as error:
            raise CommandError(error.code, f"{sent} of {len(keys)} keys were transmitted. {key} was not confirmed. "
                                           f"{error}") from error
        if not sent:
            desk.record("Remote key" if len(keys) == 1 else f"{len(keys)} remote keys")
        desk.progress(sent + 1, len(keys))
    # The picture before the last key, so a wait for a new one cannot miss its effect.
    return {**outcome(desk, transmitted=len(keys)), "picture": seen}


def hold_buttons(desk, buttons, seconds, confirm_reset=False):
    board, strip = desk.board, desk.window.keys
    if not strip.live:
        raise CommandError(NOT_READY, "The TV's buttons do not work before its standby controller runs.")
    if strip.mask or board.keypad.mask:
        raise CommandError(BUSY, "Somebody is pressing the TV's buttons.")
    if (kind(board) == "card" and "input" in buttons and seconds >= commands.SETUP_HOLD_SECONDS
            and not confirm_reset):
        raise CommandError(FORBIDDEN, "TV firmware reads this long hold of input as a setup command. With "
                                      "volume-down it erases the TV's setup on the working card. Ask the user, then "
                                      "send confirm_reset true.")
    mask = sum(commands.BUTTONS[name] for name in buttons)
    # The controller's own clock times the press, as for the window's buttons.
    limit = time.monotonic() + 15 + 4 * seconds * board.clock_divisor
    held = renew = 0
    seen = desk.window.panel.pictures
    desk.record(f"{len(buttons)} TV button{'s' * (len(buttons) > 1)} held")
    try:
        while held < seconds * 1000:
            now = time.monotonic()
            if renew and board.keypad.mask != mask:
                raise CommandError(FAILED, f"The hold ended after {held / 1000:.1f} TV seconds, because the user "
                                           "pressed another button or the TV lost power.")
            if now > limit:
                raise CommandError(FAILED, f"The TV's controller counted only {held / 1000:.1f} seconds. "
                                           "The buttons are released.")
            if now >= renew:
                strip.send.emit(contacts.packet(mask))
                renew = now + contacts.HEARTBEAT_MS / 1000
            yield
            held = board.keypad.status()["held_ms"] if board.keypad.mask == mask else held
            desk.progress(round(held / 1000, 1), seconds)
    finally:
        if desk.alive and board.keypad.mask == mask:
            strip.send.emit(contacts.CANCEL)
    return {**outcome(desk, held_seconds=round(held / 1000, 1)), "picture": seen}


def choose_signal(source, port, wanted, form):
    """The generator signal with exactly these values that is nearest to the socket's last one."""
    readers = {"resolution": lambda s: commands.resolution(s.mode), "refresh": lambda s: float(s.rate.split()[0]),
               "aspect": lambda s: s.mode.aspect, "color": lambda s: commands.COLORS[s.color]}
    choices, given = [s for s in source.modes.values() if sx7a_format.fits(s, form)], []
    if form:
        given.append(f"format {commands.FORMATS[form]}")
    for name, read in readers.items():
        if name not in wanted:
            continue
        matching = [s for s in choices if read(s) == wanted[name]]
        if not matching:
            offered = dict.fromkeys(str(read(s)).removesuffix(".0") for s in choices)
            raise invalid(f"{port} has no signal with {name} {wanted[name]}{' and ' * bool(given)}{', '.join(given)}. "
                          f"It offers {', '.join(offered)}.")
        choices = matching
        given.append(f"{name} {wanted[name]}")
    current = source.modes[source.word]
    same = [s for s in choices if s.mode.resolution == current.mode.resolution]
    return source.nearest(same or choices, current.word & 511, current.color).word


def check_cec(desk, port, device, kind, action):
    """Refuse an HDMI-CEC device where none can be, and a button on one that cannot speak."""
    adding = kind not in (None, "none")
    if port not in commands.HDMI_PORTS or (device == "none" and (adding or action)):
        raise invalid("cec and cec_action belong to an HDMI port with something plugged in.")
    if desk.board.driver and (adding or action):
        raise CommandError(NOT_READY, "The hardware bench has no standby controller, which runs HDMI-CEC.")
    if action is None:
        return
    index = commands.HDMI_PORTS.index(port)
    present = commands.CEC_DEVICES[desk.board.cables.cec[index]]
    if present == "none" or kind not in (None, present):
        raise invalid(f"cec_action needs a device that is already there. {port} has {present}.")
    if action == "play" and present != "playback":
        raise invalid("Only a playback device can play.")
    report = desk.window.inputs.observations["sockets"]["cables"].get("cec")
    if not report or not report.devices[index].registered:
        raise CommandError(NOT_READY, "The HDMI-CEC device has no address yet. The cec topic of emulator_read_board "
                                      "shows when it has one.")


def connect(desk, port, device, audio=None, cec=None, cec_action=None, hdcp=None, format=None, **wanted):
    board, inputs = desk.board, desk.window.inputs
    if port in commands.USB_PORTS:
        index = commands.USB_PORTS.index(port)
        if board.driver or index >= len(board.usb.selected):
            raise CommandError(NOT_READY, f"The {kind(board)} has no {port}.")
        offered = [name for name, choice in commands.DRIVES.items() if choice in board.usb.options(index)]
    else:
        offered = commands.SOCKETS[port]
    if device not in offered:
        raise invalid(f"{port} accepts {', '.join(offered)}.")
    if (wanted or audio) and device not in commands.PATTERNS:
        raise invalid(f"{', '.join(commands.SIGNAL)} describe a pattern, so device must be test-pattern or "
                      "moving-pattern.")
    if cec or cec_action:
        check_cec(desk, port, device, cec, cec_action)
    if hdcp:
        if device not in commands.PATTERNS or port not in commands.HDMI_PORTS[:sx7a_hdcp.PORTS]:
            raise invalid("hdcp belongs to a pattern on hdmi1 to hdmi4.")
        if board.driver:
            raise CommandError(NOT_READY, "The hardware bench has no HDMI receiver that could answer.")
    form = None if format is None else commands.FORMATS.index(format)
    if format:
        if device not in commands.PATTERNS:
            raise invalid("format belongs to a pattern.")
        if form not in sx7a_format.offered(list(commands.SOCKETS).index(port)):
            raise invalid("hdr10 works on hdmi1 to hdmi4. The converter behind hdmi5 does not know it.")
    seen = desk.window.panel.pictures
    if port in commands.USB_PORTS:
        try:
            inputs.connect_usb(index, commands.DRIVES[device])
        except (OSError, RuntimeError, ValueError) as exc:
            raise CommandError(FAILED, f"The TV's USB port did not take the change. {problem(exc)}") from exc
    else:
        index = list(commands.SOCKETS).index(port)
        word = None
        if device in commands.PATTERNS:
            word = choose_signal(inputs.source(index), port, wanted,
                                 board.cables.formats[index] if form is None else form)
        inputs.connect_port(index, offered.index(device), word=word,
                            audio=None if audio is None else commands.AUDIO.index(audio),
                            cec=None if cec is None else commands.CEC_DEVICES.index(cec),
                            hdcp=None if hdcp is None else commands.HDCP.index(hdcp), form=form)
        if cec_action and not inputs.ask_cec(index, commands.CEC_ACTIONS[cec_action]):
            raise CommandError(BUSY, "The HDMI-CEC device has not finished the last request.")
    desk.record(" · ".join([port, device, *(f"CEC {word}" for word in (cec, cec_action) if word)]))
    return {**outcome(desk, port=port, **connections(desk.window)[port]), "picture": seen}


def set_light(desk, level=None, attached=None):
    inputs = desk.window.inputs
    if level is None and attached is None:
        raise invalid("Give level, attached or both.")
    present = bool(inputs.sensor.currentData())
    if attached is not None and attached != present and not desk.board.driver:
        raise CommandError(NOT_READY, "The light sensor can be attached or removed only on the hardware bench. "
                                      "The user can do that before starting the TV.")
    if level is not None and not (present if attached is None else attached):
        raise CommandError(NOT_READY, "No light sensor is attached.")
    if attached is not None:
        inputs.sensor.setCurrentIndex(int(attached))
    if level is not None:
        inputs.slider.setValue(level)
    sensor = light.light_status(desk.board.video)
    desk.record("Light sensor changed")
    return outcome(desk, attached=sensor is not None, level=sensor["level"] if sensor else None)


def power(desk, action, clock_divisor=None, cores=None):
    window, board = desk.window, desk.board
    if clock_divisor is not None and action != "cold-boot":
        raise invalid("clock_divisor belongs to cold-boot.")
    if (cores is not None) != (action == "cores"):
        raise invalid("The action cores needs the value cores, and no other action takes it.")
    if action == "cores":
        if board.driver:
            raise CommandError(NOT_READY, "The hardware bench has no ARM cores.")
        window.paced.setChecked(cores == "tv")
        return outcome(desk, action=action, cores=board.cores)
    if action == "cold-boot":
        if board.driver:
            raise CommandError(NOT_READY, "The hardware bench has no processors to restart.")
        if not board.can_cold_boot():
            raise CommandError(NOT_READY, "A cold boot needs standby with no button pressed. Use action standby first.")
        desk.record("Cold boot")
        try:
            started = window.cold_start(clock_divisor)
        except ValueError as exc:
            raise CommandError(NOT_READY, str(exc)) from exc
        if not started:
            raise CommandError(FAILED, f"The TV has stopped: {board.error}")
        return outcome(desk, action=action, clock_divisor=board.clock_divisor)
    wanted = action == "standby"
    seen, pressed = window.panel.pictures, board.standby != wanted
    if pressed:
        yield from press(desk, "power")
        desk.record("Power key")
        limit = time.monotonic() + POWER_SECONDS
        while board.standby != wanted and time.monotonic() < limit:
            yield
    return {**outcome(desk, action=action, pressed=pressed, confirmed=board.standby == wanted), "picture": seen}


def save(desk, what, file):
    if desk.folder is None:
        raise CommandError(NOT_READY, "The user granted no folder for files. The emulator has to start with "
                                      "--save-folder and an existing folder.")
    if what == "card" and desk.board.driver:
        raise CommandError(NOT_READY, "The hardware bench has no card.")
    if what == "card" and not desk.board.standby:
        raise CommandError(NOT_READY, "Saving the card needs standby. Use emulator_power with action standby first.")
    target = desk.folder.new(file, commands.FILES[what])
    try:
        if what == "picture":
            access.write_new(target, encode(picture(desk.window)))
        else:
            desk.session.write_card(target, desk.progress)
    except FileExistsError as exc:
        raise invalid(f"{file} exists already. Choose a new name. Existing files are never replaced.") from exc
    except InterruptedError as exc:
        if desk.job.cancelled:
            raise
        raise CommandError(FAILED, "The user cancelled the save. No file was written.") from exc
    except (OSError, ValueError) as exc:
        raise CommandError(FAILED, f"The file was not saved. {problem(exc)}") from exc
    desk.record("Picture saved" if what == "picture" else "Card saved")
    return outcome(desk, saved=str(target), bytes=target.stat().st_size)


ACTIONS = {name: usable(action) for name, action in {
    "emulator_press_keys": press_keys, "emulator_hold_buttons": hold_buttons, "emulator_connect": connect,
    "emulator_set_light": set_light, "emulator_power": power, "emulator_save": save}.items()}
