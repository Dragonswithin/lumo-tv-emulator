# M60-D1 emulator handoff · December 22, 2026

This file is for whoever continues the M60-D1 work in this checkout. It
gives the state of the models, what is still open and how to repeat the
runs. Results are in [STARTUP](STARTUP.md), device behavior in
[HARDWARE](HARDWARE.md) and planned work in the [roadmap](ROADMAP.md).

## Where things stand

The stock group 215 image now runs from a fresh installation through
setup to SmartCast Home, and through its everyday features. The
[feature results](STARTUP.md#stock-features) list what was shown and what
limits remain. The runs depend on a few documented
[guest-file changes](STARTUP.md#guest-file-changes), because the
[secure world and the factory's keys](STARTUP.md#not-emulated) cannot be
emulated.

| Area | State |
| --- | --- |
| Setup and Home | A fresh card reaches the language page at normal speed. Online setup and the SmartCast update were done at quarter speed. Home runs at half speed |
| Settings | Every page opened, one safe value changed on each |
| Graphics | No rejected draw in the last two runs through Home, settings, media and apps |
| Video and sound | H.264, HEVC and VP9 files, HDMI pictures and sound, unprotected live channels |
| Speed | The last walks used `--clock-divisor 2`. Normal speed was too fast for Home on the development host |
| Not emulated | Protected playback, Netflix, optical sound, panel dimming, anything that needs a factory certificate |

## Checkout and build state

- Work on `main`. It holds everything described here.
- `.gitignore` is an allowlist. Add every new source file there, or Git
  never shows it.
- Kept build products are `build/bench.so` and `build/engines`. Vendor
  material and the private harness stay out of this repository.
- The open firmware (`lumo-tv`) was not changed. The private harness has
  its own pinned engines. Coordinate new pins with its owner.

## What changed

Results and reasons are in the linked sections. This table only says where
to look.

| Area | Owner | Details |
| --- | --- | --- |
| Graphics | `hardware/lumo-{gpu-jobs,commands,vertex-job,general,pixel,pixel-decode,texture,depth,writeback,draw,raster}.h` | [Programs, lists and primitives](HARDWARE.md#general-pixel-programs-and-primitives), [write-back](HARDWARE.md#tile-write-back) |
| 2D engine | `hardware/lumo-2d.h` | [Coverage table](HARDWARE.md#hardware-coverage) |
| Processors | `hardware/lumo-{locks,wakeup}.h`, `hardware/sx7a-event.patch` | [Locks and wake-ups](HARDWARE.md#locks-and-wake-ups-between-processors) |
| Video decoders | `hardware/avd-*.{h,c}` in a process of their own, `hardware/lumo-{avd,vdsp,g2,window}.h`, `sim/decoder.py` | [Video decoding](HARDWARE.md#video-decoding-and-scan-out) |
| Transport streams | `hardware/lumo-tsp.h` | [Video decoding](HARDWARE.md#video-decoding-and-scan-out) |
| Picture window | `sim/sx7a_window.py`, `hardware/lumo-mpegdisp.h` | [Video decoding](HARDWARE.md#video-decoding-and-scan-out) |
| Sound | `hardware/lumo-{audio,audio-in,hdmi-audio,sound}.h`, `sim/sound.py` | [HDMI sound](HARDWARE.md#hdmi-sound) |
| HDMI | `hardware/lumo-{retimer,connectors,receiver,edid,ddc}.h` | [Retimer](HARDWARE.md#hdmi-1-retimer), [CEC wire](HARDWARE.md#hdmi-cec-wire) |
| Converter and light sensor | `hardware/lumo-frcx.h` | [Ambient light](STARTUP.md#ambient-light) |
| Internet uplink | `native/router-policy.h` | [Network choice](BUILD.md#network-uplink) |
| Timing and startup | `hardware/lumo-{clock,panel,arm-timer,media-timer,startup}.h`, `hardware/sx7*.patch`, `sim/sx7a_timing.py` | [Startup](STARTUP.md#startup-reliability) |
| Mixer and panel rates | `hardware/lumo-{blend,panel,feed}.h` | [Mixer interrupts](STARTUP.md#mixer-interrupt-rates), [films, 2160p and 120 Hz](STARTUP.md#decoded-video-2160p-and-120-hz), [film start](STARTUP.md#phase-step-when-a-film-starts) |
| Layers | `sim/sx7a_mixer.py`, `hardware/lumo-blend.h` | [HDMI 5 layers](HARDWARE.md#comparing-hdmi-5-layers) |

Three rules cost time to learn.

- **Never make black pixels transparent.** A closed overlay keeps opaque
  black at the same address. Only its enable bits tell whether it is shown.
- **Check the model before blaming the stock software.** HEVC at half
  speed looked like a stock defect. The decoder model reported its time
  stamps in the wrong unit. Compare with the physical TV's log, or read
  what the driver expects, before writing a problem off.
- **Compare how a state begins, not only its average.** During films the
  panel was 0.04 Hz off. The TV's recording showed no settling at all, which
  led to a [frame length](STARTUP.md#phase-step-when-a-film-starts) that the
  model refused.

## Open, in this order

1. **Speed.** Home runs at half speed on the development host. Try normal
   speed again, now that graphics jobs run beside the ARM, and measure where
   the time goes. See the [roadmap](ROADMAP.md).
2. **Graphics gaps** that no stock screen has used so far are
   [listed](HARDWARE.md#general-pixel-programs-and-primitives) with the
   model. The board monitor's rejection counters show when one matters.
3. **HDMI-CEC device.** The bus works, but nothing answers on it. A model
   of one device would exercise device control and the audio return channel.
4. **HDMI 1 acquisition.** A missing HDMI 1 profile and a missing cover
   clear after 576p → 480i each occurred once, and neither came back in
   12 and 15 later tries. The cause is unknown.
5. **Interlaced line limits.** In the regular model the driver compares
   against zero and falls back. Supplying the progressive estimate still
   missed the minimum by 14 to 21 lines. [The measurements](STARTUP.md#interlaced-line-limits)
   are kept. Watch the low halves of processor A `+0x34` and `+0x38` when the
   mode changes, and do not force the minimum.
6. **Display clocks that are still provisional.** Interlaced inputs, PC
   timings at 70 to 75 Hz, HDMI 5 and a panel without a picture run at
   exactly 60 Hz. The TV was [measured](STARTUP.md#mixer-interrupt-rates)
   with one source on HDMI 5, 1080p at 120 Hz, and on Home. A second source
   there, for example at 50 Hz, would show whether that output is fixed. It
   takes a read of `/proc/interrupts` and `/proc/timer_list`, nothing else.
7. **Bluetooth.** Test it with Lumo TV. The stock software leaves it
   [switched off](STARTUP.md#phones-cast-and-bluetooth), so a stock run
   proves nothing about it.

### Experiments that were not adopted

- **ARM event delivery.** Two variants were compared with the engine's
  "kick the first pending CPU under the global lock". One broadcast the halt
  condition without forcing a running CPU out of translated code. The other
  set the event under QEMU's read lock and took the global lock only for a
  CPU that may wait in WFE. All 24 synthetic stress trials ended with the
  right counts. The second variant was two to four times faster on bursts of
  events (104 and 86 ms against 353 and 363 ms) but not on handshakes under
  four host CPUs (1,496 and 1,807 ms against 893 and 1,665 ms). A stock
  comparison stopped after one of 12 boots. A third variant kept a waiting
  core awake for a moment. It did not stop the late lock releases that the
  [wake-up rule](HARDWARE.md#locks-and-wake-ups-between-processors) now
  prevents, and with that rule it changed nothing. Review lost wakeups, the
  WFE idle check and reset behavior before trying any of them again.
- **Interpolating the controller clock.** Spreading each published batch
  over host time removed almost all repeated timer ticks (985 to 1 of 2,048
  replies). It nearly doubled the display processor's host time slices
  (28,305 to 55,886), and the 99th percentile delay moved from 531 to
  465 µs. A version for the ARM timer too made that delay worse, 354 to
  391 µs. First count how often stock software reads the same ARM timer
  value twice. That was never measured.
- **Skipping the CPU-side RAM wait check** saved host scheduling and made the
  slowest responses slower. The [check](STARTUP.md#media-scheduler-wakeups)
  stays.

## Repeat a stock run

1. Prepare a group 215 card with the private harness and apply the
   [guest-file changes](STARTUP.md#guest-file-changes) to a copy.
   Setup's online update installs the AirPlay package. Make that change
   right after the update's restart: turn the TV off, save the card and
   change the copy. Setup continues from there.
2. Start it with internet access and a light sensor.

   ```sh
   python3 -B -m sim --card /path/to/copy.img --clock-divisor 2 \
     --network ethernet --light 600
   ```

3. A card that has finished setup shows Home after three to five host
   minutes, or later on a busy host. Keys sent while Home loads are lost.
   After an app, Home needs one to two host minutes to come back. If
   **SmartCast is loading** stays, the host was
   [too busy](STARTUP.md#effects-of-the-slower-clock) for this speed.
4. Watch **Hardware → Board**. Graphics rejections must stay at zero and the
   watchdog count must keep rising. A cold boot in the event list is a reset.
5. Plug a USB drive in after Home has drawn. Cards and drives are copies, so
   nothing is kept unless you save the card in standby.

The scripted driver for these runs, with key presses, waits, screenshots
and a reader for the guest's log, was private and is deleted. The
[commands for assistants and scripts](BUILD.md#ai-assistants-and-scripts)
cover the key presses, waits and screenshots. They return no log text, and
no stock guest has run with them yet.
A guest needs about 10 GiB of memory. Run one at a time.

## Last checks

Run on December 22, 2026, when the change to the display clocks was
complete. Afterwards one long test was split in two and one comment in a
model changed. Both parts pass, and the rebuilt engines are identical.

| Check | Result |
| --- | --- |
| `make engines` for both boards | Pass |
| `make check`, `make check-hdmi`, `make check-uhd` | Pass, 335 tests and all model programs |
| `make check-offscreen` | Pass, including the generated boots with HDMI, USB, Ethernet and pause |
| 52 model programs with address and undefined-behavior checks | Pass |
| `git diff --check` and the links between documents | Clean |

For this change the stock image only ran for the clocks, at half speed: a
film from USB, HDMI 1 at 2160p and at 1080p with 100 and 120 Hz, and Home
with its trailers. During a trailer the panel settles at 47.952 Hz. The TV
was measured at 47.953 Hz.

The last walk through all stock features came before it. It took 100 minutes
at half speed without a reset, a freeze or a rejected draw. Other programs
kept the host busy, so SmartCast's launcher sometimes
[missed its deadlines](STARTUP.md#effects-of-the-slower-clock). Two short
runs at quarter speed followed, for the sound of a USB file and for live
channel 624. The first one also showed what the AirPlay package does when it
[stays mounted](STARTUP.md#guest-file-changes).

## Operating constraints

- Test one issue at a time with a short check of its own: one test module,
  one model test, or one page, app or channel in the stock guest. Do not
  walk through every app again after each change. Run the complete project
  checks once, when a set of changes is finished.
- Run automated desktop and guest checks offscreen and muted.
  `make check-offscreen` sets that up. The owner likes to watch stock runs,
  so those opened a normal window.
- Use disposable copies of cards. Never commit vendor files or anything
  copied from them, device data, accounts, credentials or raw logs.
- The physical TV is only for read-only comparisons and normal reboots with
  the owner's approval. Never run experimental code on it, write to it or
  touch its boot path.
- Do not sign in to services or accept new terms without the owner.
- On the development host run builds and tests through the project-step
  wrapper named in the workspace instructions, and check that its scratch
  directory is gone afterwards. Do not stop another session's jobs.

## Would a TV app help?

A small observer app could time software events after it starts. It could
not tell when light reaches the panel, explain an earlier watchdog reset or
see the order of layers. One earlier read-only trial ran beside stock apps
and was removed. A camera on the screen remains the better comparison for
menu response.
