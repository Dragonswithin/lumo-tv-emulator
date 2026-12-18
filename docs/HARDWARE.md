# Hardware coverage

One board is targeted, the SX7A 488 configuration of the VIZIO M60-D1.
Register behavior is an approximation. A guest request or a positive result
from the synthetic driver is insufficient evidence of physical TV support.

| Component | What is modeled | Limits |
| --- | --- | --- |
| CPU and storage | Four Cortex-A9 cores, memory banks, interrupts, timers, SDHCI and eMMC transfers | The boot handoff models the first twelve sectors. Cycle accuracy and complete OS boot remain unverified. |
| Media processors | Separate MIPS display and AV processors, shared RAM, register windows and release conditions | Incomplete decoder and media pipeline. No protected playback. |
| Controller | C52 code uploaded by the guest, keypad ladders, IR waveforms, power events and panel signals | The bench directly samples the device models. It does not execute the C52 program. |
| Graphics | 2D operations, parts of the Utgard graphics pipeline, plane flips and timing | Supported shader, texture and blend cases are limited. A chart does not exercise the entire GPU. |
| HDMI 1–4 | Shared receiver, cable sensing, timing, AVI packets and silent stereo PCM status | One receiver can lock at a time. Synthetic EDID and source choices may exceed real support. |
| HDMI 5 | Separate converter and status path | Reports sampled rates in whole kHz. No bit-depth readback. |
| Light sensor and amplifier | Optional JSA1130 I²C transactions, TAS5707 controls and mute status | Raw light counts have no lux calibration. The meter scales a register. There is no audible output. |
| Other connectors | Component, composite, line audio and optical cable state | No analog waveforms or optical streams. |
| Networking and Bluetooth | Ethernet and WLAN device logic, USB and synthetic Bluetooth controller fixtures | Isolated. No external network, physical Bluetooth, pairing or phone control. |

## Reading the bench

**Signal locked** means the receiver sees a stable source. The chart is a
second observation, taken only once that signal has been sampled and routed.
The generated chart is SDR. It can show color sampling and geometry without
claiming HDR, HDCP, panel calibration or full-rate OS rendering.

**IR ready** describes the local transmitter. The bench handles discrete HDMI
selection, Input cycling, power, volume, mute, screen blanking and Exit.
Other keys can exercise transmission and edge counting. The bench cannot
launch apps or run reset or setup flows. Those behaviors require guest software.

**Board monitor** shows the two ADC channels, the most recent infrared edge
count, light readback when attached and the amplifier register when available.
Bench samples come from a test driver. With a local card the guest controls
the receiver and other devices.

## Startup and scanout

The CPU viewer checks the converter and direct display paths at each
completed switch. The direct path can target 1080p or 4K with a 1080p
source. The startup plane uses 480 × 270 pixels from the running guest,
centered over one quarter of the panel width and height. No startup artwork
is included in the source tree.

The viewer checks both switch counters around the whole pair of layers.
A change during a read keeps the preceding frame until a stable pair is
available. Turning both planes off clears the graphics. Run
`python3 -m unittest tests.test_scanout` to exercise these cases in
anonymous memory.

The status line describes the last stable graphics pair. A transparent
page can flip successfully while leaving the input or a solid converter
color visible. Screen power blanks the entire panel. The **Board monitor**
shows C52 time, watchdog requests seen by the controller, primary and
overlay flip counts, GPU passes and clears. A rejected GPU submission is
counted under the stage that declined it. These are device observations.
They cannot confirm that an OS service started.

### Local boot observation

A disposable, unprovisioned M60-D1 installation with the panel converter
configured and an empty factory filesystem ran for 114 host seconds at
`--clock-divisor 2`. The C52 advanced about 57 seconds. The application
sent five watchdog requests. The viewer followed red, green, blue, black
and white fills, eight primary flips and one overlay flip. Both sampled
1080p layers were transparent. This run did not show the setup wizard.
The test image is private. Use `make check-boot` for the reproducible
CPU and scanout check with generated graphics.

## Implementation

- [Device models and CPU integration](../hardware/)
- [Hardware bench driver](../native/bench.c)
- [CPU startup, release and power transitions](../sim/machine.py)
- [Virtual inputs and the Qt desktop](../sim/desktop.py)
- [Synthetic fixtures](../tests/)
