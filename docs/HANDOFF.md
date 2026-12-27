# M60-D1 emulator handoff

**Owner hold, December 27 at 15:48 UTC. Stop all work, including offline
tests and TV status reads, until Ken explicitly resumes it.** Start with
the [December 27 handoff](HANDOFF-2026-12-27.md). It identifies the last
verified engines, unfinished changes and the first checks still needed.

Later that day Ken asked for the [memory guard](HARDWARE.md#memory-guard) and
for every other place where the TV refuses or waits and the emulator did not.
That work is in the same working tree. [What no model
answers](HARDWARE.md#what-no-model-answers) lists what remains. The complete
project checks passed with all of it on December 27, including the tests of the
mixer timing that the handoff calls untested. The hold still covers the
handoff's other steps.

## December 24, 2026 background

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
| Setup and Home | A fresh card reaches the language page at normal speed. Online setup and the SmartCast update were done at quarter speed. Home runs at normal speed |
| Settings | Every page opened, one safe value changed on each |
| Graphics | No rejected draw in the last two runs through Home, settings, media and apps |
| Video and sound | H.264, HEVC and VP9 files, web videos, HDMI pictures and sound, the optical output, unprotected live channels |
| HDMI-CEC | The stock software controls a virtual player and sound bar. The player wakes the TV and turns it off |
| Speed | At normal speed Home starts about as fast [as on a TV](STARTUP.md#speed-beside-a-tv) on the development host. The feature walks ran at half speed and slower |
| Not emulated | Protected playback, Netflix, anything that needs a factory certificate |

## Checkout and build state

- Work on `main`.
- `.gitignore` is an allowlist. Add every new source file there, or Git
  never shows it.
- Kept build products are `build/bench.so` and `build/engines`. Run `make
  engines` after a change to `hardware/`, `native/` or a patch. The app
  refuses engines from before the [own standby
  controller](HARDWARE.md#standby-controller).
- Vendor material and the private harness stay out of this repository.
- The open firmware (`lumo-tv`) was not changed. The private harness has
  its own pinned engines. Coordinate new pins with its owner.

## What changed

Results and reasons are in the linked sections. This table only says where
to look.

| Area | Owner | Details |
| --- | --- | --- |
| Graphics | `hardware/lumo-{gpu-jobs,commands,vertex-job,general,multisample,pixel,pixel-decode,sampling,texture,depth,writeback,draw,raster}.h` | [Programs, lists and primitives](HARDWARE.md#general-pixel-programs-and-primitives), [write-back](HARDWARE.md#tile-write-back) |
| 2D engine | `hardware/lumo-2d.h` | [Coverage table](HARDWARE.md#hardware-coverage) |
| Processors | `hardware/lumo-{locks,wakeup}.h`, `hardware/sx7-{speed,tlbi,locks,asid,lookup}.patch` | [Locks and wake-ups](HARDWARE.md#locks-and-wake-ups-between-processors), [ARM engine](HARDWARE.md#arm-engine) |
| Standby controller | `hardware/lumo-{c52,8052}.h`, `native/controller.cpp`, `sim/sx7_controller.py` | [Standby controller](HARDWARE.md#standby-controller) |
| Video decoders | `hardware/avd-*.{h,c}` in a process of their own, `hardware/lumo-{avd,vdsp,g2,window}.h`, `sim/decoder.py` | [De-interlacer](HARDWARE.md#de-interlacer), [video decoding](HARDWARE.md#video-decoding-and-scan-out) |
| Transport streams | `hardware/lumo-tsp.h` | [Video decoding](HARDWARE.md#video-decoding-and-scan-out) |
| Picture window | `sim/sx7a_window.py`, `hardware/lumo-mpegdisp.h` | [Picture placement](HARDWARE.md#picture-placement) |
| Late lines on HDMI 1 to 4 | `sim/sx7a_line_start.py` | [Green bars](HARDWARE.md#green-bars-without-game-low-latency) |
| Sound | `hardware/lumo-{audio,audio-in,coded,delay,hdmi-audio,route,sound,spdif,srs,tone}.h`, `sim/{sound,sound_path,optical}.py` | [HDMI sound](HARDWARE.md#hdmi-sound), [optical output](HARDWARE.md#optical-output) |
| HDMI | `hardware/lumo-{retimer,connectors,receiver,edid,ddc}.h` | [Retimer](HARDWARE.md#hdmi-1-retimer), [CEC wire](HARDWARE.md#hdmi-cec-wire) |
| HDMI-CEC devices | `hardware/lumo-{cec,cec-wire,cec-device,cec-link}.h`, `sim/sx7a_cec.py` | [CEC wire](HARDWARE.md#hdmi-cec-wire) |
| Converter, backlight and light sensor | `hardware/lumo-{frcx,backlight,picture}.h`, `native/color.h`, `sim/{backlight,dimming,picture_color}.py` | [Panel backlight](HARDWARE.md#panel-backlight), [picture settings](HARDWARE.md#picture-settings), [ambient light](STARTUP.md#ambient-light) |
| Input pins and second SD host | `hardware/lumo-{gpio,slot}.h` | [HDMI 5 cable events](HARDWARE.md#hdmi-5-cable-events), [second SD host](HARDWARE.md#second-sd-host) |
| Interrupt counts | `hardware/lumo-arm-irqs.h`, `hardware/sx7a-arm-irqs.patch`, `sim/board_counters.py` | [Interrupts beside a TV](STARTUP.md#interrupts-beside-a-tv) |
| Internet uplink | `native/router-policy.h` | [Network choice](BUILD.md#network-uplink) |
| Timing and startup | `hardware/lumo-{clock,panel,arm-timer,media-timer,startup}.h`, `hardware/sx7*.patch`, `sim/sx7a_timing.py` | [Startup](STARTUP.md#startup-reliability) |
| Mixer and panel rates | `hardware/lumo-{blend,panel,feed}.h` | [Mixer interrupts](STARTUP.md#mixer-interrupt-rates), [films, 2160p and 120 Hz](STARTUP.md#decoded-video-2160p-and-120-hz), [film start](STARTUP.md#phase-step-when-a-film-starts) |
| Layers | `sim/sx7a_mixer.py`, `hardware/lumo-blend.h` | [HDMI 5 layers](HARDWARE.md#comparing-hdmi-5-layers) |

Four rules cost time to learn.

- **Never make black pixels transparent.** A closed overlay keeps opaque
  black at the same address. Only its enable bits tell whether it is shown.
- **Check the model before blaming the stock software.** HEVC at half
  speed looked like a stock defect. The decoder model reported its time
  stamps in the wrong unit. A web video that stood still after a jump looked
  like a slow host. The decoder model had kept its own place in a ring that
  the driver had started over. Compare with the physical TV's log, or read
  what the driver expects, before writing a problem off.
- **Compare how a state begins, not only its average.** During films the
  panel was 0.04 Hz off. The TV's recording showed no settling at all, which
  led to a [frame length](STARTUP.md#phase-step-when-a-film-starts) that the
  model refused.
- **Take the newest engine patch out first.** If the ARM side misbehaves,
  remove one patch at a time, from `sx7-lookup` over `sx7-asid`,
  `sx7-locks` and `sx7-tlbi` to `sx7-speed`, then the 2 MiB alignment in
  `sim/process.py`. For a new QEMU version or a changed patch run
  `make check-stress`. QEMU without `sx7-asid` fails it within seconds.

## Open, in this order

1. **Bluetooth.** Test it with Lumo TV. The stock software leaves it
   [switched off](STARTUP.md#phones-cast-and-bluetooth), so a stock run
   proves nothing about it.
2. **Rates that were not measured on a TV.** The stock program treats an
   interlaced picture as one frame per field, and [does not follow PC timings
   at 70 to 75 Hz](STARTUP.md#display-processor-and-panel-clocks). The guest
   behaves that way. A source with 1080i at 59.94 Hz on HDMI 1 to 4, or an
   interlaced video from USB, would settle the first on a TV: the picture
   mixer runs at 59.940 Hz if the TV counts fields and at 60.023 Hz if it does
   not. A computer at 75 Hz would settle the second, with 60.023 Hz expected.
   It takes a read of `/proc/interrupts` and `/proc/timer_list`, nothing else.
3. **Sound that stops while the picture goes on.** Not reproduced since the
   [ARM engine](HARDWARE.md#arm-engine) became faster, cause not proven. In the
   welcome video of setup it happened twice in three plays at half speed, on
   the engines before that. Both times the guest had fallen behind and the
   sound had run dry just before. On December 23, 2026 a synthetic 60-second
   clip played three times at half speed in the same player, once with a jump,
   with sound to its end. The sound never ran dry in these plays, so they do
   not show what would happen if it did. The [fault after a
   jump](HARDWARE.md#video-decoding-and-scan-out), which is fixed, is a
   different one. The leading idea is the stock software's own answer to a late
   processor: it drops late sound without giving the space back. Nothing more
   is planned unless it comes back.
4. **One late process of the web shell.** It starts after 26 to 33 s in the
   emulator and after 12.7 s [on a TV](STARTUP.md#speed-beside-a-tv). The
   reason is not known. The network may play a part.
5. **E-AC-3 from HDMI leaves the optical output dark.** The stock software
   selects no sender for it. A sound bar on a TV was [silent
   too](HARDWARE.md#optical-output).
6. **Graphics gaps** that no stock screen has used so far are
   [listed](HARDWARE.md#general-pixel-programs-and-primitives) with the
   model. The board monitor's rejection counters show when one matters.
7. **An invalid EDID on HDMI 1, seen twice.** In two stock boots on December
   24, 2026 the port stayed at **Failed check Extension layout**, so a sound
   bar waited for hot plug the first time and a test pattern got **No
   Signal** the second time. A restart of the TV helped. The cause is not
   known. Twelve short boots in between gave four valid EDIDs each.
8. **A USB drive pulled out during a full-screen film.** On December 24, 2026
   the guest was reset by its watchdog afterwards, once in one try. It is not
   known whether a TV does the same.
9. **Approximated sound.** [Surround Sound, Volume Leveling and the equalizer
   curves](HARDWARE.md#sound-processing) need a measured TV to become exact.
10. **Approximated colors.** [Picture settings](HARDWARE.md#picture-settings)
    follow the converter's curves, but how strongly its hardware acts on them
    was not measured.
11. **Start of the converter.** The model takes 5.55 s, between two starts of a
    TV with 5.5 and 5.6 s. What the converter does with more than 32 bytes of
    waiting commands was not seen.
12. **A cold start on HDMI 5 with a YCbCr source.** The stock software then
    names RGB, which the model shows as
    [wrong colors](HARDWARE.md#picture-settings) unless the signal returns
    afterwards. This start was not tried here, nor compared with a TV.

### Experiments that were not adopted

- **ARM event delivery.** Two variants were compared with "kick the first
  pending CPU under the global lock". One broadcast the halt condition without
  forcing a running CPU out of translated code. The other set the event under
  QEMU's read lock and took the global lock only for a CPU that may wait in
  WFE. It was two to four times faster on bursts of events (104 and 86 ms
  against 353 and 363 ms) but not on handshakes under four host CPUs (1,496 and
  1,807 ms against 893 and 1,665 ms). `sx7-locks` now works like the second
  one, and a core about to sleep looks once more under the lock. A third variant kept a
  waiting core awake for a moment. It did not stop the late lock releases that
  the [wake-up rule](HARDWARE.md#locks-and-wake-ups-between-processors) now
  prevents, and with that rule it changed nothing.
- **Faster drawing.** An engine that skipped all drawing answered the remote
  on Home no sooner than the complete one. The drawing thread takes 0.1 to
  0.2 host processors there. Faster shader programs would not be noticed.
- **Letting the AV core sleep.** Its program polls all the time and costs one
  host processor, also when nothing plays. Sleeping between polls would save
  that, but it changes the timing that the guest sees. The owner decided on
  December 23, 2026 to leave it.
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
   python3 -B -m sim --card /path/to/copy.img --network ethernet --light 600
   ```

3. A card that has finished setup shows Home after about a minute and a half.
   Keys sent while Home loads are lost. After an app, Home needs a while to
   come back. If the screen stays black or **SmartCast is loading** stays,
   the host was [too busy](STARTUP.md#effects-of-the-slower-clock). Switch to
   HDMI 2 and press Home, or start again with `--clock-divisor 2`.
4. Watch **Hardware → Board**. Graphics rejections must stay at zero and the
   watchdog count must keep rising. A cold boot in the event list is a reset.
5. Plug a USB drive in after Home has drawn. Cards and drives are copies, so
   nothing is kept unless you save the card in standby.

The [commands for assistants and scripts](BUILD.md#ai-assistants-and-scripts)
cover key presses, cables, waits and screenshots. All of them have been used
on a running stock guest, also to save a whole card. Only a cold boot and a
cancelled save have not been tried there. They return no log text.
A guest needs about 10 GiB of memory. Run one at a time.

## Last checks

Run on December 24, 2026, with the engines that belong to these sources.

| Check | Result |
| --- | --- |
| `make engines` for both boards | Pass |
| `make check` | Pass, 385 tests and all model programs |
| `make check-hdmi`, `make check-uhd` | Pass |
| `make check-offscreen` | Pass, including the generated boots with HDMI, USB, Ethernet and pause |
| `make check-stress` | Pass, one million rounds on each of the four ARM cores. Not repeated for the de-interlacer and later changes, which leave the ARM engine alone |
| `git diff --check` and the links between documents | Clean |

The stock image ran with them at normal speed:

- SmartCast Home with its pictures, about 90 seconds after the start.
- A web clip of 60 seconds with sound to the end. After the last fix in the
  decoder, four jumps in it.
- A video from USB with sound. After the de-interlacer, two 1080i clips: video
  at 60 pictures per second and a film in 3:2 cadence at 42, as intended.
- AC-3 and E-AC-3 tones on HDMI 1 and 5, clean on the speakers. AC-3 also
  left the optical output.
- An equalizer preset changed the recorded speaker tone. Lip Sync 0 to 5
  moved the delay by 300 ms.
- Surround Sound and Volume Leveling changed the recorded speaker tone from
  HDMI 2. The sound bar at HDMI 1 opened the return channel.
- Panel backlight with Auto Brightness on and off. The **Session** switch, HDR
  and Clear Action were not tried there.
- A CEC player on HDMI 2 that turned the TV off and woke it again.
- The commands for assistants: state, keys and pictures over MCP, a saved
  picture and standby through `call`.

The last walk through all stock features is older. It took 100 minutes at half
speed without a reset, a freeze or a rejected draw.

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
