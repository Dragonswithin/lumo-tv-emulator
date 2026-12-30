# SPDX-License-Identifier: GPL-2.0-or-later
"""In-memory Classic headphones. Count complete SBC packets, never save or play sound."""

from bumble import a2dp, avdtp, device, keys, link, rtp

from .classic_controller import ClassicController

NAME = "Lumo Headphones"
ADDRESS = "02:57:07:21:07:03"
# 44.1 and 48 kHz, all channel modes, block lengths, subbands and allocation
# methods, bitpool 2..53. One media endpoint, no content protection.
SBC = a2dp.SbcMediaCodecInformation
CAPABILITY = SBC.from_bytes(bytes.fromhex("3f ff 02 35"))


def _configuration(services):
    """AVDTP chooses one value per field and a bitpool interval."""
    codecs = [s for s in services if isinstance(s, avdtp.MediaCodecCapabilities)]
    if len(codecs) != 1:
        return None
    codec = codecs[0]
    if codec.media_type != avdtp.MediaType.AUDIO or codec.media_codec_type != a2dp.CodecType.SBC:
        return None
    info = codec.media_codec_information
    for name in ("sampling_frequency", "channel_mode", "block_length", "subbands", "allocation_method"):
        choice = getattr(info, name)
        if choice.bit_count() != 1 or not choice & getattr(CAPABILITY, name):
            return None
    if (CAPABILITY.minimum_bitpool_value <= info.minimum_bitpool_value
            <= info.maximum_bitpool_value <= CAPABILITY.maximum_bitpool_value):
        return info
    return None


def _crc(frame, scale_bits):
    """SBC CRC-8 covers the header after sync, joint flags and scale factors."""
    crc = 0x0f
    for start, bits in ((1, 16), (4, scale_bits)):
        for i in range(bits):
            bit = frame[start + i // 8] >> (7 - i % 8) & 1
            crc = ((crc << 1) & 255) ^ (0x1d if bit ^ (crc >> 7) else 0)
    return crc


def _samples(payload, info):
    """Check every frame before charging any of this RTP payload."""
    if not payload or not 1 <= payload[0] <= 15:  # no fragments or reserved bits
        return 0
    # AVDTP fields use one-hot masks, SBC uses the index from the high bit.
    frequency = 4 - info.sampling_frequency.bit_length()
    mode = 4 - info.channel_mode.bit_length()
    block_index = 4 - info.block_length.bit_length()
    bands = 8 if info.subbands == SBC.Subbands.S_8 else 4
    blocks = 4 * (block_index + 1)
    channels = 1 if mode == a2dp.SBC_MONO_CHANNEL_MODE else 2
    joint = bands if mode == a2dp.SBC_JOINT_STEREO_CHANNEL_MODE else 0
    flags = (frequency << 6 | block_index << 4 | mode << 2 |
             (info.allocation_method == SBC.AllocationMethod.SNR) << 1 | (bands == 8))
    scale_bits = 4 * bands * channels + joint
    at = 1
    for _ in range(payload[0]):
        if at + 4 > len(payload) or payload[at] != a2dp.SBC_SYNC_WORD or payload[at + 1] != flags:
            return 0
        pool = payload[at + 2]
        if not info.minimum_bitpool_value <= pool <= info.maximum_bitpool_value:
            return 0
        bits = scale_bits + blocks * pool * (2 if mode == a2dp.SBC_DUAL_CHANNEL_MODE else 1)
        end = at + 4 + (bits + 7) // 8
        if end > len(payload) or _crc(payload[at:end], scale_bits) != payload[at + 3]:
            return 0
        at = end
    return blocks * bands * payload[0] if at == len(payload) else 0


class _Endpoint(avdtp.LocalSink):
    def __init__(self, protocol, headphones):
        super().__init__(protocol, 1, avdtp.MediaCodecCapabilities(
            avdtp.MediaType.AUDIO, a2dp.CodecType.SBC, CAPABILITY))
        self.headphones = headphones
        self.sequence = None

    async def on_set_configuration_command(self, configuration):
        categories = {s.service_category for s in configuration}
        info = _configuration(configuration)
        if (len(configuration) != 2 or info is None or
                categories != {avdtp.ServiceCategory.MEDIA_TRANSPORT, avdtp.ServiceCategory.MEDIA_CODEC}):
            return avdtp.Set_Configuration_Reject(avdtp.ServiceCategory.MEDIA_CODEC,
                                                  avdtp.ErrorCode.UNSUPPORTED_CONFIGURATION)
        self.info = info
        self.headphones.rate = 48000 if info.sampling_frequency == SBC.SamplingFrequency.SF_48000 else 44100
        self.sequence = None
        return await super().on_set_configuration_command(configuration)

    async def on_reconfigure_command(self, configuration):
        # This fixture requires a fresh configuration after closing the stream.
        return avdtp.Reconfigure_Reject(avdtp.ServiceCategory.MEDIA_CODEC, avdtp.ErrorCode.UNSUPPORTED_CONFIGURATION)

    def on_avdtp_packet(self, packet):
        hp = self.headphones
        # This sink takes RTP v2 without padding or extension headers.
        if (self.stream.state != avdtp.State.STREAMING or len(packet) < 12 or
                packet[0] & 0xf0 != 0x80 or len(packet) <= 12 + (packet[0] & 15) * 4):
            hp.errors += 1
            return
        media = rtp.MediaPacket.from_bytes(packet)
        samples = _samples(media.payload, self.info)
        if not samples:
            hp.errors += 1
            return
        if self.sequence is not None and media.sequence_number != self.sequence:
            hp.gaps += 1
        self.sequence = (media.sequence_number + 1) & 0xffff
        hp.packets += 1
        hp.frames += media.payload[0]
        hp.samples += samples
        hp.bytes += len(media.payload) - 1
        self.emit(self.EVENT_RTP_PACKET, media)


class Headphones:
    def __init__(self, dev):
        self.device = dev
        self.packets = self.frames = self.samples = self.bytes = 0
        self.errors = self.gaps = self.rate = 0
        self.listener = avdtp.Listener.for_device(dev)
        self.listener.on(self.listener.EVENT_CONNECTION, self._connected)

    def _connected(self, protocol):
        protocol.local_endpoints.append(_Endpoint(protocol, self))

    def status(self):
        conn = next(iter(self.device.connections.values()), None)
        playing = any(stream.state == avdtp.State.STREAMING and stream.rtp_channel
                      for protocol in self.listener.servers.values() for stream in protocol.streams.values())
        return dict(name="headphones", address=ADDRESS, connected=bool(conn),
                    encrypted=bool(conn and conn.is_encrypted), bonded=bool(self.device.keystore.all_keys),
                    streaming=playing, rate=self.rate, packets=self.packets, frames=self.frames,
                    bytes=self.bytes, samples=self.samples, errors=self.errors, gaps=self.gaps)


async def create(air, stack):
    if not isinstance(air, link.LocalLink):
        raise ValueError("The headphone fixture needs a LocalLink")
    radio = ClassicController(NAME, link=air, public_address=ADDRESS)
    stack.callback(air.remove_controller, radio)
    stack.callback(radio.stop_inquiry)
    config = device.DeviceConfiguration(name=NAME, class_of_device=0x240418, classic_enabled=True,
                                        classic_sc_enabled=False, le_enabled=False)
    dev = device.Device.from_config_with_hci(config, radio, radio)
    dev.keystore = keys.MemoryKeyStore()
    dev.sdp_service_records = {0x10001: a2dp.make_audio_sink_service_sdp_records(0x10001)}
    headphones = Headphones(dev)
    await dev.power_on()
    stack.push_async_callback(dev.power_off)
    return headphones
