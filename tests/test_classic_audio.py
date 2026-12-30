# SPDX-License-Identifier: GPL-2.0-or-later
"""An offline A2DP source and headphones, with Lumo TV's locked Bumble on PYTHONPATH."""
import asyncio
from contextlib import AsyncExitStack
from importlib.util import find_spec
import subprocess
import unittest

AVAILABLE = find_spec("bumble") is not None
if AVAILABLE:
    from bumble import a2dp, avdtp, core, device, keys, link, rtp, sdp
    from sim import classic_audio
    from sim.classic_controller import ClassicController


def _clip():
    # 80 ms gives 30 complete 128-sample frames at 48 kHz.
    return subprocess.check_output([
        "ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i",
        "sine=frequency=997:sample_rate=48000:duration=0.080",
        "-ac", "2", "-c:a", "sbc", "-b:a", "328k", "-f", "sbc", "pipe:1",
    ], timeout=10)


def _decode(encoded):
    return subprocess.check_output([
        "ffmpeg", "-nostdin", "-loglevel", "error", "-xerror",
        "-f", "sbc", "-i", "pipe:0", "-f", "s16le", "pipe:1",
    ], input=encoded, timeout=10)


async def stream_clip(connection, *, encoded=None):
    """Send a generated clip via any paired test host, including the ARM USB transport."""
    if encoded is None:
        encoded = await asyncio.to_thread(_clip)
    # Stereo, loudness, 16 blocks, 8 subbands. Five frames per packet
    # exceed the TV controller's 508-byte ACL limit and require reassembly.
    assert len(encoded) % 30 == 0
    size = len(encoded) // 30
    assert all(encoded[i:i + 2] == b"\x9c\xf9" for i in range(0, len(encoded), size))
    async with sdp.Client(connection) as client:
        assert await client.search_services([core.BT_AUDIO_SINK_SERVICE])
        version = await avdtp.find_avdtp_service_with_sdp_client(client)
        assert version == (1, 3)
    protocol = await avdtp.Protocol.connect(connection, version)
    await protocol.discover_remote_endpoints()
    sink = protocol.find_remote_sink_by_codec(avdtp.MediaType.AUDIO, a2dp.CodecType.SBC)
    assert sink is not None
    info = a2dp.SbcMediaCodecInformation.from_bytes(bytes.fromhex("12 15 02 35"))
    codec = avdtp.MediaCodecCapabilities(avdtp.MediaType.AUDIO, a2dp.CodecType.SBC, info)
    source = protocol.add_source(codec, None)
    stream = await protocol.create_stream(source, sink)
    await stream.start()
    for i in range(6):
        payload = b"\x05" + encoded[5 * i * size:5 * (i + 1) * size]
        packet = rtp.MediaPacket(2, 0, 0, 0, 0xfffd + i, i * 640, 1, [], 96, payload)
        assert 508 < len(bytes(packet)) <= stream.rtp_channel.peer_mtu
        stream.send_media_packet(packet)
    await stream.stop()
    await stream.close()
    await protocol.l2cap_channel.disconnect()
    return dict(packets=6, frames=30, samples=3840, rate=48000, bytes=len(encoded), errors=0, gaps=0)


@unittest.skipUnless(AVAILABLE, "Opt in with Lumo TV's locked Bumble")
class Audio(unittest.IsolatedAsyncioTestCase):
    async def test_stream(self):
        air = link.LocalLink()
        self.addCleanup(self.assertFalse, air.controllers)
        stack = await self.enterAsyncContext(AsyncExitStack())
        headphones = await classic_audio.create(air, stack)
        received = bytearray()

        def observe(protocol):
            sink, = protocol.local_endpoints
            sink.on(sink.EVENT_RTP_PACKET, lambda p: received.extend(p.payload[1:]))

        headphones.listener.on(headphones.listener.EVENT_CONNECTION, observe)
        radio = ClassicController("TV", link=air, public_address="02:57:07:21:05:03")
        radio.acl_data_packet_length = 508
        stack.callback(air.remove_controller, radio)
        config = device.DeviceConfiguration(name="TV", classic_enabled=True,
                                            classic_sc_enabled=False, le_enabled=False)
        tv = device.Device.from_config_with_hci(config, radio, radio)
        tv.keystore = keys.MemoryKeyStore()
        async with asyncio.timeout(15):
            await tv.power_on()
            stack.push_async_callback(tv.power_off)
            peer = await tv.connect_classic(classic_audio.ADDRESS)
            await peer.authenticate()
            await peer.encrypt()
            # A source must select one sampling rate. Advertising both
            # rates back as a configuration must not start a stream.
            protocol = await avdtp.Protocol.connect(peer)
            endpoint, = await protocol.discover_remote_endpoints()
            with self.assertRaises(core.ProtocolError) as refused:
                await protocol.set_configuration(endpoint.seid, 1, endpoint.capabilities)
            self.assertEqual(refused.exception.error_code, avdtp.ErrorCode.UNSUPPORTED_CONFIGURATION)
            self.assertFalse(headphones.status()["streaming"])
            await protocol.l2cap_channel.disconnect()
            encoded = await asyncio.to_thread(_clip)
            expected = await stream_clip(peer, encoded=encoded)
            status = headphones.status()
            self.assertTrue(status["connected"] and status["encrypted"] and status["bonded"])
            self.assertFalse(status["streaming"])
            self.assertEqual({k: status[k] for k in expected}, expected)
            await peer.disconnect()
            await asyncio.sleep(0)
            self.assertFalse(headphones.status()["connected"])
        self.assertEqual(received, encoded)
        actual = await asyncio.to_thread(_decode, bytes(received))
        self.assertEqual(actual, await asyncio.to_thread(_decode, encoded))
        self.assertEqual(len(actual), 3840 * 2 * 2)
        self.assertTrue(any(actual))

    async def test_incomplete_or_inconsistent_sbc(self):
        encoded = await asyncio.to_thread(_clip)
        frame = encoded[:len(encoded) // 30]
        info = a2dp.SbcMediaCodecInformation.from_bytes(bytes.fromhex("12 15 02 35"))
        self.assertEqual(classic_audio._samples(b"\x01" + frame, info), 128)
        corrupt = bytearray(frame)
        corrupt[3] ^= 1
        for data in (b"", b"\x81" + frame, b"\x01" + corrupt, b"\x02" + frame, b"\x01" + frame[:-1],
                     b"\x01" + frame + b"\0"):
            self.assertEqual(classic_audio._samples(data, info), 0)
