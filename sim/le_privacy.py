# SPDX-License-Identifier: GPL-2.0-or-later
"""Private addresses and passkey input for the two offline MX fixtures."""

import asyncio
import secrets

from bumble import controller, hci, keys, link, pairing, smp


class _KeyboardSession(smp.Session):
    # Legacy Just Works never asks the delegate for confirmation. Require
    # display capability before letting Bumble negotiate the pairing.
    def on_smp_pairing_request_command(self, command):
        if command.io_capability not in (smp.IoCapability.DISPLAY_ONLY, smp.IoCapability.DISPLAY_YES_NO,
                                         smp.IoCapability.KEYBOARD_DISPLAY):
            self.send_pairing_failed(smp.ErrorCode.AUTHENTICATION_REQUIREMENTS)
            return
        super().on_smp_pairing_request_command(command)


class _Keyboard(pairing.PairingDelegate):
    def __init__(self):
        super().__init__(self.IoCapability.KEYBOARD_INPUT_ONLY)
        self.pending = None

    async def get_number(self):
        if self.pending is not None:
            return None
        self.pending = asyncio.get_running_loop().create_future()
        try:
            # Bumble cancels this delegate call on disconnection.
            return await self.pending
        finally:
            self.pending = None


class _Pairing:
    def __init__(self, name, secure):
        self.keyboard = _Keyboard() if name == "mx-keyboard" else None
        self.secure = secure

    def __call__(self, connection):
        return pairing.PairingConfig(sc=self.secure, mitm=self.keyboard is not None,
                                     delegate=self.keyboard,
                                     identity_address_type=pairing.PairingConfig.AddressType.RANDOM)


def waiting(dev) -> bool:
    """Whether this keyboard is currently asking for a number, without exposing it."""
    config = dev.pairing_config_factory
    if not isinstance(config, _Pairing) or config.keyboard is None:
        return False
    pending = config.keyboard.pending
    return pending is not None and not pending.done()


async def enter_passkey(dev, digits: str):
    """Type the six digits displayed by the simulated central, once per request."""
    if not waiting(dev):
        raise ValueError("No pending keyboard passkey request")
    if not isinstance(digits, str) or len(digits) != 6 or not digits.isascii() or not digits.isdigit():
        raise ValueError("Expected six ASCII digits")
    dev.pairing_config_factory.keyboard.pending.set_result(int(digits))


def _check_idle(dev):
    radio = dev.host.controller
    if not (isinstance(radio, controller.Controller) and isinstance(radio.link, link.LocalLink)
            and isinstance(dev.keystore, keys.MemoryKeyStore)):
        raise ValueError("Expected a virtual LocalLink peripheral and memory-only bonds")
    if not dev.powered_on or dev.connections or dev.is_advertising:
        raise ValueError("Expected a powered, disconnected peripheral with advertising stopped")


async def configure(dev, name: str, secure: bool):
    """Set up one newly powered peripheral. Its static address stays the SMP identity."""
    _check_idle(dev)
    if name not in ("mx-keyboard", "mx-mouse") or type(secure) is not bool:
        raise ValueError("Expected an MX fixture and a boolean Secure Connections setting")
    if isinstance(dev.pairing_config_factory, _Pairing) or dev.keystore.all_keys or not dev.static_address.is_static:
        raise ValueError("Expected a fresh peripheral with a static random identity")
    # Each fixture has its own ephemeral IRK for the lifetime of this lab.
    dev.irk = secrets.token_bytes(16)
    dev.pairing_config_factory = _Pairing(name, secure)
    if name == "mx-keyboard":
        dev.smp_manager.session_proxy = _KeyboardSession
    await rotate(dev)


async def rotate(dev) -> hci.Address:
    """Change the on-air address between advertisements, preserving all bonds."""
    _check_idle(dev)
    if not isinstance(dev.pairing_config_factory, _Pairing):
        raise ValueError("Expected an MX fixture")
    address = hci.Address.generate_private_address(dev.irk)
    while address == dev.random_address:
        address = hci.Address.generate_private_address(dev.irk)
    # Locked Bumble's Device.update_rpa sends the old address to the
    # controller. Set the newly generated one before updating the host.
    await dev.send_sync_command(hci.HCI_LE_Set_Random_Address_Command(random_address=address))
    dev.random_address = address
    return address
