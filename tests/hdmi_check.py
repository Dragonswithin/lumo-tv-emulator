# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise all generated HDMI formats and audio choices without a desktop or sound device."""

from contextlib import ExitStack

from sim import hdmi, pcm, sx7a_cables as cables
from sim.board import Bench


def check_audio(port, mode, state):
    wire = state["sockets"]["cables"]
    loop = state["tone"]
    rate, bits = cables.PCM[mode - 1] if mode else (0, 0)
    if port == 4:
        status = wire["converter_status"]
        assert status["status_read"] and status["valid"] and status["khz"] == rate // 1000
        bits = 16  # The HDMI 5 diagnostic has a fixed precision.
    elif mode:
        audio = wire["audio"]
        assert all(audio[key] for key in ("valid", "packet_read", "clock_read", "rate_read", "detector_read"))
        assert (audio["port"], audio["rate"], audio["depth"]) == (port + 1, rate, bits)
    else:
        assert not wire.get("audio")
    if not mode:
        assert loop is None
        return
    assert loop and loop.port == port + 1 and loop.rate == rate
    assert len(loop.samples) == rate // 100 * pcm.FRAME.size
    # Check actual sample precision, including the lowest bit in use.
    left_bits = right_bits = 0
    for left, right in pcm.FRAME.iter_unpack(loop.samples):
        left_bits |= left
        right_bits |= right
    for used in (left_bits, right_bits):
        assert (used & -used) == 1 << (32 - bits)


def main():
    if not __debug__:
        raise SystemExit("Run with Python assertions enabled")
    total = 0
    with ExitStack() as stack:
        board = Bench(stack)
        initial = board.cables.devices.copy()
        for port, socket in enumerate(cables.HDMI):
            checked = 0
            for mode in range(len(cables.PCM) + 1):
                sweep = hdmi.Sweep(board, port, "formats")
                board.cables.connect(board.video, cables.audio_packet(port, mode))
                try:
                    for signal in sweep.cases:
                        result, state = sweep.next()
                        assert result.signal == signal and not result.failures, result.failures
                        check_audio(port, mode, state)
                        checked += 1
                except AssertionError as exc:
                    audio = cables.PCM[mode - 1] if mode else "off"
                    raise AssertionError(f"{socket.name}, {signal.mode.resolution}, {signal.rate}, "
                                         f"{signal.sampling}, audio {audio}") from exc
                finally:
                    board.cables.connect(board.video, cables.audio_packet(port, 0))
                    sweep.restore()
                assert board.port == 0 and board.cables.devices == initial and not any(board.cables.audio)
                restored = board.observe()
                assert restored["sockets"]["cables"]["active"] == 1 and not restored["tone"]
            total += checked
            print(f"PASS  {socket.name} · {checked:,} video and audio combinations", flush=True)
    print(f"PASS  {total:,} combinations and restoration of the original input")


if __name__ == "__main__":
    main()
