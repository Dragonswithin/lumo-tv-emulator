# SPDX-License-Identifier: GPL-2.0-or-later
"""An input-only BR/EDR keyboard and two-stick pad for the private LocalLink."""

import hid_lab
from bumble import core, device, hid, keys, link, sdp

from .classic_controller import ClassicController


# Original pad layout, not a vendor descriptor. X/Y, Z/Rz, eight compass
# directions (8 is neutral), 14 buttons and six reserved bits. Both devices
# have report ID 1, carried in-band by HIDP unlike a GATT notification.
PAD_MAP = bytes.fromhex(
    "05 01 09 05 a1 01 85 01 09 30 09 31 09 32 09 35 15 00 26 ff 00 75 08 95 04 81 02 "
    "09 39 25 07 35 00 46 3b 01 65 14 75 04 95 01 81 42 65 00 45 00 "
    "05 09 19 01 29 0e 25 01 75 01 95 0e 81 02 75 06 95 01 81 01 c0")
HANDLE = 0x10001


def _number(value, limit):
    return type(value) is int and 0 <= value <= limit


def _keyboard(*, keys=(), modifiers=0):
    if not (_number(modifiers, 255) and isinstance(keys, (tuple, list)) and len(keys) <= 6
            and all(_number(key, 101) and key >= 4 for key in keys) and len(set(keys)) == len(keys)):
        raise ValueError("Expected a modifier byte and up to six distinct keyboard usages 4..101")
    return bytes([modifiers, 0, *keys]).ljust(8, b"\0")


def _pad(*, left=(128, 128), right=(128, 128), dpad=8, buttons=0):
    """Buttons from bit 0 are square, cross, circle, triangle, L1/R1,
    L2/R2, share, options, L3/R3, guide and pad click. D-pad 0 is up.
    """
    for stick in (left, right):
        if not isinstance(stick, (tuple, list)) or len(stick) != 2 or not all(_number(v, 255) for v in stick):
            raise ValueError("Expected two 8-bit coordinates per stick")
    if not _number(dpad, 8) or not _number(buttons, 0x3fff):
        raise ValueError("Expected clockwise direction 0..7 or neutral 8 and a 14-bit button mask")
    return bytes([*left, *right]) + (dpad | buttons << 4).to_bytes(3, "little")


def _record(label, subclass, report_map):
    element = sdp.DataElement
    seq, uuid = element.sequence, element.uuid
    byte, word = element.unsigned_integer_8, element.unsigned_integer_16
    service = uuid(core.BT_HUMAN_INTERFACE_DEVICE_SERVICE)

    def protocol(psm):
        return seq([seq([uuid(core.BT_L2CAP_PROTOCOL_ID), word(psm)]), seq([uuid(core.BT_HIDP_PROTOCOL_ID)])])

    attributes = {
        sdp.SDP_SERVICE_RECORD_HANDLE_ATTRIBUTE_ID: element.unsigned_integer_32(HANDLE),
        sdp.SDP_SERVICE_CLASS_ID_LIST_ATTRIBUTE_ID: seq([service]),
        sdp.SDP_PROTOCOL_DESCRIPTOR_LIST_ATTRIBUTE_ID: protocol(hid.HID_CONTROL_PSM),
        sdp.SDP_BROWSE_GROUP_LIST_ATTRIBUTE_ID: seq([uuid(core.UUID.from_16_bits(0x1002))]),
        sdp.SDP_LANGUAGE_BASE_ATTRIBUTE_ID_LIST_ATTRIBUTE_ID: seq([word(0x656e), word(106), word(0x100)]),
        sdp.SDP_BLUETOOTH_PROFILE_DESCRIPTOR_LIST_ATTRIBUTE_ID: seq([seq([service, word(0x0101)])]),
        sdp.SDP_ADDITIONAL_PROTOCOL_DESCRIPTOR_LIST_ATTRIBUTE_ID: seq([protocol(hid.HID_INTERRUPT_PSM)]),
        0x0100: element.text_string(label.encode("ascii")),
        0x0201: word(0x0111),  # HID parser version
        0x0202: byte(subclass),
        0x0203: byte(0),  # no country-specific layout
        0x0204: element.boolean(False),  # virtual cable
        0x0205: element.boolean(False),  # host initiates reconnect
        0x0206: seq([seq([byte(0x22), element.text_string(report_map)])]),
        0x0207: seq([seq([word(0x0409), word(0x0100)])]),
        0x0209: element.boolean(True),  # battery-powered
        0x020a: element.boolean(False),  # no remote wake
        0x020d: element.boolean(True),  # normally connectable
        0x020e: element.boolean(subclass == 0x40),  # boot keyboard
    }
    return [sdp.ServiceAttribute(key, value) for key, value in attributes.items()]


class Accessory:
    def __init__(self, dev, encode):
        self.device, self.encode = dev, encode
        self.hid = hid.Device(dev)
        self.hid.register_get_report_cb(self._get_report)
        self.hid.register_get_protocol_cb(self._get_protocol)
        self.hid.register_set_protocol_cb(self._set_protocol)
        self.hid.on(hid.HID.EVENT_SUSPEND, self._suspend)
        self.hid.on(hid.HID.EVENT_EXIT_SUSPEND, self._resume)
        dev.on(dev.EVENT_CONNECTION, self._connect)
        self._reset()

    def _connect(self, connection):
        connection.once(connection.EVENT_DISCONNECTION, self._reset)

    def _reset(self, _reason=None):
        self.protocol = hid.Message.ProtocolMode.REPORT_PROTOCOL
        self._resume()

    def _suspend(self):
        self.suspended = True
        self.report = self.encode()

    def _resume(self):
        self.suspended = False
        self.report = self.encode()

    def _get_protocol(self):
        return hid.Device.GetSetStatus(bytes([self.protocol]), hid.Device.GetSetReturn.SUCCESS)

    def _set_protocol(self, mode):
        if mode == hid.Message.ProtocolMode.BOOT_PROTOCOL and self.encode != _keyboard:
            return hid.Device.GetSetStatus(status=hid.Device.GetSetReturn.ERR_UNSUPPORTED_REQUEST)
        self.protocol = mode
        return hid.Device.GetSetStatus(status=hid.Device.GetSetReturn.SUCCESS)

    def _get_report(self, report_id, report_type, size):
        result = hid.Device.GetSetReturn
        if report_id != 1:
            return hid.Device.GetSetStatus(status=result.REPORT_ID_NOT_FOUND)
        if report_type != hid.Message.ReportType.INPUT_REPORT or not self._ready(False):
            return hid.Device.GetSetStatus(status=result.ERR_UNSUPPORTED_REQUEST)
        # Bumble prepends the ID to the control reply. A nonzero buffer
        # limit includes this byte.
        data = self.report[:size - 1] if size else self.report
        return hid.Device.GetSetStatus(data, result.SUCCESS)

    def _ready(self, interrupt):
        connection = self.hid.connection
        channels = [self.hid.l2cap_ctrl_channel]
        if interrupt:
            channels.append(self.hid.l2cap_intr_channel)
        return (connection and connection.is_encrypted and not self.suspended and
                all(c and c.connection is connection and c.state == c.State.OPEN for c in channels))

    @property
    def ready(self):
        return bool(self._ready(True))

    async def send(self, **kwargs):
        """Send one complete input snapshot. Omit all arguments to release."""
        if not self.ready:
            raise ValueError("Expected an active, encrypted HID control and interrupt pair")
        self.report = self.encode(**kwargs)
        self.hid.send_data(b"\x01" + self.report)


async def create(air, stack, name):
    if not isinstance(air, link.LocalLink) or name not in ("keyboard", "pad"):
        raise ValueError("Expected LocalLink and keyboard or pad")
    if name == "keyboard":
        index, subclass, report_map, encode = 1, 0x40, hid_lab.FIXTURES[0].report_map, _keyboard
    else:
        index, subclass, report_map, encode = 2, 0x08, PAD_MAP, _pad
    label = f"Lab {name}"
    radio = ClassicController(label, link=air, public_address=f"02:57:07:21:07:{index:02X}")
    stack.callback(air.remove_controller, radio)
    stack.callback(radio.stop_inquiry)
    config = device.DeviceConfiguration(name=label, le_enabled=False, classic_enabled=True,
                                        classic_sc_enabled=False, class_of_device=0x500 | subclass)
    dev = device.Device.from_config_with_hci(config, radio, radio)
    dev.keystore = keys.MemoryKeyStore()
    dev.sdp_service_records = {HANDLE: _record(label, subclass, report_map)}
    accessory = Accessory(dev, encode)
    await dev.power_on()
    stack.push_async_callback(dev.power_off)
    return accessory
