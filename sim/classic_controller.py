# SPDX-License-Identifier: GPL-2.0-or-later
"""BR/EDR on the opt-in virtual link, alongside Bumble's LE controller.

Bumble handles ACL, baseband connections, Secure Simple Pairing (SSP),
user confirmations and link-key generation. The lab models inquiry and
the HCI authentication/encryption state of two in-memory peers. There is
no physical transport, over-the-air cipher or persistent key storage here.
"""

import asyncio
import dataclasses
import hmac

from bumble import controller, core, hci, lmp
from bumble.link import LocalLink


ERROR = hci.HCI_ErrorCode
FEATURE = hci.LmpFeatureMask
STATUS = hci.HCI_StatusReturnParameters


class ClassicController(controller.Controller):
    # The M60-D1 reported separate Classic and LE pools in 1005 and 2002.
    # Use the same limits on our in-memory peers, including on the return
    # path. The TV's controller-to-host fragment boundaries are unmeasured.
    acl_data_packet_length = 1021
    total_num_acl_data_packets = 8
    le_acl_data_packet_length = 27
    total_num_le_acl_data_packets = 15
    le_features = hci.LeFeatureMask(0x1f)  # 2003, LE through 4.1
    lmp_features = (FEATURE.LE_SUPPORTED_CONTROLLER | FEATURE.EXTENDED_FEATURES | FEATURE.ENCRYPTION |
                    FEATURE.RSSI_WITH_INQUIRY_RESULTS | FEATURE.EXTENDED_INQUIRY_RESPONSE |
                    FEATURE.SECURE_SIMPLE_PAIRING_CONTROLLER_SUPPORT | FEATURE.ENCAPSULATED_PDU)
    lmp_features_max_page_number = 1
    # Skip Bumble's later LE commands, including the v2 buffer query.
    supported_commands = {op for op in controller.Controller.supported_commands
                          if op < hci.HCI_LE_SET_DATA_LENGTH_COMMAND} | {
        hci.HCI_INQUIRY_COMMAND, hci.HCI_INQUIRY_CANCEL_COMMAND, hci.HCI_CREATE_CONNECTION_COMMAND,
        hci.HCI_ACCEPT_CONNECTION_REQUEST_COMMAND, hci.HCI_REJECT_CONNECTION_REQUEST_COMMAND,
        hci.HCI_LINK_KEY_REQUEST_REPLY_COMMAND, hci.HCI_LINK_KEY_REQUEST_NEGATIVE_REPLY_COMMAND,
        hci.HCI_AUTHENTICATION_REQUESTED_COMMAND, hci.HCI_SET_CONNECTION_ENCRYPTION_COMMAND,
        hci.HCI_REMOTE_NAME_REQUEST_COMMAND, hci.HCI_READ_REMOTE_SUPPORTED_FEATURES_COMMAND,
        hci.HCI_READ_REMOTE_EXTENDED_FEATURES_COMMAND, hci.HCI_IO_CAPABILITY_REQUEST_REPLY_COMMAND,
        hci.HCI_IO_CAPABILITY_REQUEST_NEGATIVE_REPLY_COMMAND, hci.HCI_USER_CONFIRMATION_REQUEST_REPLY_COMMAND,
        hci.HCI_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY_COMMAND, hci.HCI_READ_ENCRYPTION_KEY_SIZE_COMMAND,
        hci.HCI_WRITE_INQUIRY_MODE_COMMAND, hci.HCI_WRITE_EXTENDED_INQUIRY_RESPONSE_COMMAND,
        hci.HCI_READ_CLASS_OF_DEVICE_COMMAND, hci.HCI_WRITE_CLASS_OF_DEVICE_COMMAND,
        hci.HCI_READ_LOCAL_NAME_COMMAND, hci.HCI_WRITE_LOCAL_NAME_COMMAND, hci.HCI_WRITE_SCAN_ENABLE_COMMAND,
        hci.HCI_READ_SIMPLE_PAIRING_MODE_COMMAND, hci.HCI_WRITE_SIMPLE_PAIRING_MODE_COMMAND,
    }

    def __init__(self, name, *, link, public_address):
        if not isinstance(link, LocalLink):
            raise ValueError("Expected the offline LocalLink")
        super().__init__(name, link=link, public_address=public_address)
        self.class_of_device = 0
        self.inquiry_mode = hci.HCI_STANDARD_INQUIRY_MODE
        self.eir = bytes(240)
        self.inquiry = None
        self.encrypted = set()
        self.key_requests = {}

    def on_hci_read_buffer_size_command(self, command):
        # The reported synchronous pool is one 64-byte packet. No SCO audio.
        return dataclasses.replace(super().on_hci_read_buffer_size_command(command),
                                   hc_synchronous_data_packet_length=64,
                                   hc_total_num_synchronous_data_packets=1)

    def on_hci_write_class_of_device_command(self, command):
        self.class_of_device = command.class_of_device
        return STATUS(ERROR.SUCCESS)

    def on_hci_read_class_of_device_command(self, command):
        return hci.HCI_Read_Class_Of_Device_ReturnParameters(ERROR.SUCCESS, self.class_of_device)

    def on_hci_write_secure_connections_host_support_command(self, command):
        # These classic fixtures exercise SSP only.
        if command.secure_connections_host_support:
            return STATUS(ERROR.UNSUPPORTED_FEATURE_OR_PARAMETER_VALUE_ERROR)
        return STATUS(ERROR.SUCCESS)

    def on_hci_write_extended_inquiry_response_command(self, command):
        self.eir = command.extended_inquiry_response.ljust(240, b"\0")
        return STATUS(ERROR.SUCCESS)

    def on_hci_write_inquiry_mode_command(self, command):
        if command.inquiry_mode > hci.HCI_EXTENDED_INQUIRY_MODE:
            return STATUS(ERROR.INVALID_COMMAND_PARAMETERS_ERROR)
        self.inquiry_mode = command.inquiry_mode
        return STATUS(ERROR.SUCCESS)

    def on_hci_inquiry_command(self, command):
        if self.inquiry:
            self._send_hci_command_status(ERROR.COMMAND_DISALLOWED_ERROR, command.op_code)
            return
        if command.lap not in hci.HCI_INQUIRY_LAP_NAMES or not 1 <= command.inquiry_length <= 0x30:
            self._send_hci_command_status(ERROR.INVALID_COMMAND_PARAMETERS_ERROR, command.op_code)
            return
        self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
        loop = asyncio.get_running_loop()
        deadline = loop.time() + 1.28 * command.inquiry_length
        seen = set()

        def sweep():
            for peer in sorted(self.link.controllers, key=lambda dev: bytes(dev.public_address)):
                if peer is self or not isinstance(peer, ClassicController) or not peer.classic_scan_enable & 1:
                    continue
                if command.lap == hci.HCI_LIMITED_DEDICATED_INQUIRY_LAP and not peer.class_of_device & 0x2000:
                    continue
                if peer.public_address in seen:
                    continue
                seen.add(peer.public_address)
                self._found(peer)
                if len(seen) == command.num_responses:
                    break
            left = deadline - loop.time()
            if left > 0 and (not command.num_responses or len(seen) < command.num_responses):
                self.inquiry = loop.call_later(min(left, .1), sweep)
            else:
                self.inquiry = None
                self.send_hci_packet(hci.HCI_Inquiry_Complete_Event(status=ERROR.SUCCESS))

        self.inquiry = loop.call_later(.01, sweep)

    def _found(self, peer):
        address, kind = peer.public_address, peer.class_of_device
        # One result per device, fixed signal strength and no clock offset.
        if self.inquiry_mode == hci.HCI_EXTENDED_INQUIRY_MODE:
            event = hci.HCI_Extended_Inquiry_Result_Event(1, address, 1, 0, kind, 0, -32, peer.eir)
        elif self.inquiry_mode == hci.HCI_INQUIRY_WITH_RSSI_MODE:
            event = hci.HCI_Inquiry_Result_With_RSSI_Event([address], [1], [0], [kind], [0], [-32])
        else:
            event = hci.HCI_Inquiry_Result_Event([address], [1], [0], [0], [kind], [0])
        self.send_hci_packet(event)

    def stop_inquiry(self):
        if self.inquiry:
            self.inquiry.cancel()
            self.inquiry = None

    def on_hci_inquiry_cancel_command(self, command):
        if not self.inquiry:
            return STATUS(ERROR.COMMAND_DISALLOWED_ERROR)
        self.stop_inquiry()
        return STATUS(ERROR.SUCCESS)

    def _peer(self, address):
        peer = self.link.find_classic_controller(address)
        return peer if peer is not self and isinstance(peer, ClassicController) else None

    def send_hci_packet(self, packet):
        # Bumble's base connection request always reports class zero.
        if isinstance(packet, hci.HCI_Connection_Request_Event):
            if peer := self._peer(packet.bd_addr):
                packet = dataclasses.replace(packet, class_of_device=peer.class_of_device)
        super().send_hci_packet(packet)

    def on_hci_create_connection_command(self, command):
        if command.bd_addr in self.classic_connections:
            self._send_hci_command_status(ERROR.CONNECTION_ALREADY_EXISTS_ERROR, command.op_code)
            return
        peer = self._peer(command.bd_addr)
        if not peer or not peer.classic_scan_enable & 2:
            self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
            self.on_classic_connection_complete(command.bd_addr, ERROR.PAGE_TIMEOUT_ERROR)
            return
        super().on_hci_create_connection_command(command)

    def on_hci_remote_name_request_command(self, command):
        peer = self._peer(command.bd_addr)
        if not peer or not (peer.classic_scan_enable & 2 or command.bd_addr in self.classic_connections):
            self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
            self.send_hci_packet(hci.HCI_Remote_Name_Request_Complete_Event(
                status=ERROR.PAGE_TIMEOUT_ERROR, bd_addr=command.bd_addr, remote_name=bytes(248)))
            return
        super().on_hci_remote_name_request_command(command)

    def on_hci_read_remote_version_information_command(self, command):
        conn = self.find_connection_by_handle(command.connection_handle)
        if not conn:
            self._send_hci_command_status(ERROR.UNKNOWN_CONNECTION_IDENTIFIER_ERROR, command.op_code)
            return
        peer = (self._peer(conn.peer_address) if conn.transport == core.PhysicalTransport.BR_EDR
                else self.link.find_le_controller(conn.peer_address))
        self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
        self.send_hci_packet(hci.HCI_Read_Remote_Version_Information_Complete_Event(
            ERROR.SUCCESS if peer else ERROR.PAGE_TIMEOUT_ERROR, conn.handle, peer.lmp_version if peer else 0,
            peer.manufacturer_company_identifier if peer else 0, peer.lmp_subversion if peer else 0))

    def on_hci_reject_connection_request_command(self, command):
        conn = self.classic_connections.get(command.bd_addr)
        if not conn or conn.handle:
            self._send_hci_command_status(ERROR.UNKNOWN_CONNECTION_IDENTIFIER_ERROR, command.op_code)
            return
        self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
        self.send_lmp_packet(command.bd_addr, lmp.LmpNotAccepted(lmp.Opcode.LMP_HOST_CONNECTION_REQ, command.reason))
        self.on_classic_connection_complete(command.bd_addr, command.reason)

    def on_classic_connection_complete(self, peer_address, status):
        if status:
            self.classic_connections.pop(peer_address, None)
        super().on_classic_connection_complete(peer_address, status)

    def on_classic_disconnected(self, peer_address, reason):
        self.key_requests.pop(peer_address, None)
        self.encrypted.discard(peer_address)
        super().on_classic_disconnected(peer_address, reason)

    def on_link_acl_data(self, sender_address, transport, data):
        # LocalLink delivers a complete L2CAP PDU. Keep HCI packet boundaries
        # independent of the USB bulk endpoint's 512-byte transfers.
        if transport == core.PhysicalTransport.LE:
            conn = self.le_connections.get(sender_address)
            size = self.le_acl_data_packet_length
        else:
            conn = self.classic_connections.get(sender_address)
            size = self.acl_data_packet_length
        if conn is None:
            return super().on_link_acl_data(sender_address, transport, data)
        for start in range(0, len(data), size):
            part = data[start:start + size]
            self.send_hci_packet(hci.HCI_AclDataPacket(conn.handle, 1 if start else 2, 0, len(part), part))

    def on_hci_authentication_requested_command(self, command):
        conn = self.find_classic_connection_by_handle(command.connection_handle)
        if not conn or not conn.handle:
            self._send_hci_command_status(ERROR.UNKNOWN_CONNECTION_IDENTIFIER_ERROR, command.op_code)
            return
        if conn.peer_address in self.key_requests:
            self._send_hci_command_status(ERROR.COMMAND_DISALLOWED_ERROR, command.op_code)
            return
        self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
        if conn.ssp_state.authenticated:
            self.send_hci_packet(hci.HCI_Authentication_Complete_Event(ERROR.SUCCESS, conn.handle))
            return
        # A previous comparison may have been declined on this ACL.
        # Neither side should reuse its transient confirmation on retry.
        peer = self._peer(conn.peer_address)
        other = peer.classic_connections.get(self.public_address) if peer else None
        if not other:
            self.send_hci_packet(hci.HCI_Authentication_Complete_Event(ERROR.CONNECTION_TIMEOUT_ERROR, conn.handle))
            return
        conn.ssp_state = controller.SspState()
        other.ssp_state = controller.SspState()
        self.key_requests[conn.peer_address] = "initiator"
        self.send_hci_packet(hci.HCI_Link_Key_Request_Event(conn.peer_address))

    def on_hci_link_key_request_negative_reply_command(self, command):
        if self.key_requests.get(command.bd_addr) == "initiator":
            del self.key_requests[command.bd_addr]
            # No local bond. Let Bumble start SSP and ask the two hosts to confirm.
            return super().on_hci_link_key_request_negative_reply_command(command)
        return self._bond_reply(command.bd_addr, None)

    def on_hci_link_key_request_reply_command(self, command):
        return self._bond_reply(command.bd_addr, command.link_key)

    def _bond_reply(self, address, key):
        # A bond is usable only if both hosts still have the same link key.
        role = self.key_requests.pop(address, None)
        peer = self._peer(address)
        other = peer.classic_connections.get(self.public_address) if peer else None
        if not role or not other:
            return hci.HCI_StatusAndAddressReturnParameters(ERROR.COMMAND_DISALLOWED_ERROR, address)
        conn = self.classic_connections[address]
        conn.ssp_state.link_key = key
        if role == "initiator":
            peer.key_requests[self.public_address] = "responder"
            peer.send_hci_packet(hci.HCI_Link_Key_Request_Event(self.public_address))
        else:
            result = ERROR.PIN_OR_KEY_MISSING_ERROR if not key else ERROR.AUTHENTICATION_FAILURE_ERROR
            if key and other.ssp_state.link_key and hmac.compare_digest(key, other.ssp_state.link_key):
                result = ERROR.SUCCESS
            for radio, side in ((self, conn), (peer, other)):
                side.ssp_state.authenticated = result == ERROR.SUCCESS
                if result:
                    side.ssp_state.link_key = None
                radio.send_hci_packet(hci.HCI_Authentication_Complete_Event(result, side.handle))
        return hci.HCI_StatusAndAddressReturnParameters(ERROR.SUCCESS, address)

    def on_hci_set_connection_encryption_command(self, command):
        conn = self.find_classic_connection_by_handle(command.connection_handle)
        if not conn or not conn.handle:
            self._send_hci_command_status(ERROR.UNKNOWN_CONNECTION_IDENTIFIER_ERROR, command.op_code)
            return
        peer = self._peer(conn.peer_address)
        other = peer.classic_connections.get(self.public_address) if peer else None
        if command.encryption_enable not in (0, 1):
            self._send_hci_command_status(ERROR.INVALID_COMMAND_PARAMETERS_ERROR, command.op_code)
            return
        if (not other or not conn.ssp_state.authenticated or not other.ssp_state.authenticated
                or not conn.ssp_state.link_key or not other.ssp_state.link_key
                or not hmac.compare_digest(conn.ssp_state.link_key, other.ssp_state.link_key)):
            self._send_hci_command_status(ERROR.COMMAND_DISALLOWED_ERROR, command.op_code)
            return
        self._send_hci_command_status(ERROR.SUCCESS, command.op_code)
        for radio, side in ((self, conn), (peer, other)):
            if command.encryption_enable:
                radio.encrypted.add(side.peer_address)
            else:
                radio.encrypted.discard(side.peer_address)
            radio.send_hci_packet(hci.HCI_Encryption_Change_Event(ERROR.SUCCESS, side.handle, command.encryption_enable))

    def on_hci_read_encryption_key_size_command(self, command):
        conn = self.find_classic_connection_by_handle(command.connection_handle)
        if not conn:
            result = ERROR.UNKNOWN_CONNECTION_IDENTIFIER_ERROR
        elif conn.peer_address not in self.encrypted:
            result = ERROR.INSUFFICIENT_SECURITY_ERROR
        else:
            result = ERROR.SUCCESS
        return hci.HCI_Read_Encryption_Key_Size_ReturnParameters(
            result, command.connection_handle, 16 if result == ERROR.SUCCESS else 0)
