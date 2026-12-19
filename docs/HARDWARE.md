# Hardware coverage

The emulator uses a shared desktop and a registry of TV hardware profiles.
The first profile models the SX7A 488 board of the VIZIO M60-D1.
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
| Light sensor and amplifier | Optional JSA1130 I²C transactions, TAS5707 controls, mute and a stereo test | Raw light counts have no lux calibration. The meter scales a register. No stock audio playback. |
| Other connectors | Component, composite, line audio and optical cable state | No analog waveforms or optical streams. |
| USB | Two external ports with read-only FAT32 sample and update drives in CPU mode | Provisional socket order. Insertion and reads do not establish update acceptance or playback. |
| Networking and Bluetooth | Ethernet and WLAN device logic, internal USB radio, synthetic Bluetooth controller fixtures and an optional per-session [IPv4 uplink](BUILD.md#network-uplink) | Offline by default. The uplink reaches only public IPv4 through user-mode NAT. No physical Bluetooth, pairing or phone control. |

## Reading the bench

**Signal locked** means the receiver sees a stable source. The chart is a
second observation, taken only once that signal has been sampled and routed.
The generated chart is SDR. It can show color sampling and geometry without
claiming HDR, HDCP, panel calibration or full-rate OS rendering.

**IR ready** describes the local transmitter. The bench handles discrete HDMI
selection, Input cycling, power, volume, mute, screen blanking and Exit.
Other keys can exercise transmission and edge counting. The bench cannot
launch apps or run reset or setup flows. Those behaviors require guest software.

The monitor under **Hardware → Board** shows the two ADC channels, the most recent infrared edge
count, light readback when attached and the amplifier register when available.
Bench samples come from a test driver. With a local card the guest controls
the receiver and other devices.

Use the **Board monitor** selector to inspect one group at a time. Pausing
a guest keeps the readings available. After the first main board power
loss, switch between **Live** and **Last boot**. The latter holds the
readings just before the emulator cleared the main board. The time is
in simulated seconds from the start of the session. The event list stays
live. A wake or cold boot preserves this report until the next power loss.
The app keeps only one report in memory and discards it at session end.

To check light reads, attach **JSA1130** in **Overview** on the bench
before launching a guest. The slider supplies a raw value from 0 to
4095. **Light read** shows the last complete pair of bytes consumed by
the guest. A dash means no complete reading is available. The demo
samples while waiting for a remote command. With the sensor disconnected
it makes one request on bus 1 at address `0x44` and continues without
it. No physical sensor calibration or automatic brightness curve is
assumed.

| View | What to check |
| --- | --- |
| Overview | Controller clock, power supervision, selected USB drive reads and plane flips in CPU mode. Adjust an attached sensor here. |
| Standby controller | C52 upload size, release state, clock, instruction and ADC counts, main board power events and mailbox signals. |
| Storage | Completed eMMC operations, byte counts, read and write errors and reads from each attached USB drive. |
| Display timing | Mixer and panel boundaries, skipped edges, IRQ 116, source raises and clears, and CPU acknowledgments. |
| Media processors | Interrupt raises, timer events and clears, mailbox reads and clears, and the three AV register ports. |
| Graphics | Completed passes, clears, rectangle and triangle groups, general shader usage and rejection counts per stage. |
| Panel output | Latched graphics slots, HDMI routing, video cover, converter traffic, C52 panel bus and dimming SPI counts. |
| HDMI capture | Receiver lock, guest reads, panel route, vertical rate, sampled edges, interrupt posts and clears. Includes silent PCM format and read status on HDMI 1–4. |
| Amplifier | TAS5707 gain, mute, shutdown, serial format, oscillator trim and transfer counts. |
| I²C devices | Sensor counts, amplifier controls, plus bus, address and direction for requests with no virtual responder. |

The display and application processors have independent clock origins.
The mask, flip and unmask times all use the ARM clock. Times in the same
millisecond cannot establish ordering. Several source raises can share
one interrupt. The I²C list records counts only and cannot confirm which
devices exist on a physical set.

**Standby controller** remains live when the main processors stop.
**Stops** counts supply drops or reset assertions. **Restarts** counts
subsequent resets released with the supply on. A new cold boot replaces
the C52 and resets its counters. **Last boot** retains the previous stop.
The instruction count shows the low 32 bits and can wrap on a long run.
The clock and ADC counts can help distinguish a running controller from
a stalled one.

Mailbox counts cover ARM request and acknowledgment transitions and
C52 reply and interrupt pulses. They exclude the message contents.
**Watchdog req.** counts application watchdog requests delivered to
the C52. A request alone cannot establish that the C52 accepted it or
explain a later power loss.

**Storage** samples the ARM engine over its private monitor about once
per host second. Counts start over on each main processor launch. Standby
keeps the last sample, which can miss the final transfers before shutdown.
The reset ROM's first twelve sectors are outside the counts. An eMMC
operation can transfer one sector or a whole buffered page. The totals
exclude RPMB transactions and say nothing about the contents of the card
or whether an update succeeded. Older engines can report zero transfers
throughout a boot. Rebuild with `make engines` to enable the counters.

**Amplifier** shows the requested master and channel gains separately
from the fine adjustment. Check soft mute and shutdown even if the gain
looks normal. The serial format and slew setting describe the amplifier
registers. The emulator does not simulate a serial audio clock, volume
ramp or filter response. Older builds can show **No configuration report**.

Both the bench and CPU guest use the TAS5707 I²C interface. The bench
completes each transfer within one tick. A data write can change several
registers, so **Gain writes** and **Mute writes** can both advance with
one transfer. Selecting a register for readback does not count as a data
write. **Biquads** counts complete filter sections. **Partial** counts
writes interrupted before a register was complete. **Unsupported** counts
accesses beyond the modeled register map.

**Media processors** counts rising interrupt levels separately from
timer expirations. One interrupt can serve several sources. **Coalesced**
counts periods that elapsed while the timer flag was already pending.
The display and AV timers keep their original phase when a host callback
arrives late. A status read or clear includes any deadline that has
already passed. Disabling the timer leaves an existing flag pending until
the guest clears it. Each processor has four
inbound mailboxes. Reads count full words with a pending command.
Clears count writes by that processor that drop the pending bit.
Polling by the hardware model is excluded.

The three AV ports share a bank of 16-bit registers. **Writes** store
a value, **queries** request a register and **replies** count reads
that consume a pending answer. **Replaced** counts new queries before
the previous reply was consumed on the same port. These observations
exclude message contents, register values and guest addresses. They
do not establish that a decoder ran or an audio stream reached the
speakers. Standby clears both live reports. Older engines can show
**No counter report** even while running.

**Panel output** separates screen blanking from the color the converter
places behind the graphics. A selected graphics page can be transparent.
**Cover count** includes repeated requests for the same color. **Recent
events** records changes in the observed color and graphics layer.
The converter tracks up to 64 distinct command and argument combinations.
**Untracked** counts commands beyond that table.
The C52 panel bus counters continue through
standby and reset on a cold boot. The dimming SPI model counts transfers
without simulating the brightness of individual LEDs.

Click the TV display to send arrows and Enter as infrared buttons. Select
a port, slider or text field to use those keys there instead. The remote
and panel share the same transmitter queue.

**Hardware → Board** also keeps the most recent 64 changes in this session.
The timeline covers processor starts, power changes, graphics, card and USB activity,
light samples, amplifier mute and shutdown changes, rejected amplifier
transfers and HDMI activity. Times record when the emulator observed
the change in simulated seconds. A start records a processor launch, without
assuming that a driver or guest service loaded. The timeline excludes file
paths, remote input and guest console text. Scroll up to read earlier events
across tab changes. Scroll to the bottom to follow new events again.
Closing the session clears the list.

**Session → Pause** waits for each QEMU instance to stop and for the
C52 to acknowledge a clock hold between instruction batches. A failed
pause releases the clocks in reverse order. If the emulator cannot
confirm recovery it stops the session. Virtual standby is a separate
hardware transition that leaves the C52 running.

## HDMI checks

In **Run CPU demo**, use **Hardware → Ports** while the orange diamond
is visible. Choose a socket and **Test pattern**, then **Select HDMI**
for that port. The remote's HDMI shortcuts send the same infrared keys.
Press **OK** to leave input selection and continue the graphics demo.

The C52 decodes the infrared command. The ARM guest selects the video
path over I²C. The display MIPS handles HDMI 1–4 through a shared
receiver. HDMI 5 uses the separate converter. When both receivers hold
a signal, **Board → HDMI capture** shows both, with the routed input
first. Only the selected picture appears behind the graphics. Use
**1∶1** to inspect source pixels without the graphics, then click
it again to see the composed picture. This demo uses a small synthetic
EDID. Its advertised modes do not establish a physical TV's capabilities.

The separate Lumo TV firmware lab offers **Motion** on each generated
source. Its moving target shows one black mark per socket number.
The converter follows the selected receiver's vertical sync count,
advancing once per progressive frame or pair of interlaced fields.
It can skip to the latest picture if a tick is late. The source returns
to the original bars when motion is turned off. Static charts remain
the default for the bench, demo and firmware lab.

In the host-only `sx7pattern` memory file, the first two 32-bit words
identify a continuous lock and the routed source. The next word is an
odd/even write counter. Words 3 and 4 hold the 64-bit picture number,
low word first, with zero for the static chart. Word 5 holds the host's
per-socket motion mask. The reader checks the counter and source on both
sides of a raster copy. A retune invalidates the lock. A moving picture
keeps the same lock. Run `make check` for both receiver paths, stale
reports and incomplete copies. Rebuild the engines before using this
control in the firmware lab.

**Recent events** records each new timing read separately from the
picture becoming active. The guest can read both inputs, select one
and still leave a solid color over it. In that case **HDMI capture**
shows **Selected · timing read**, the current cover and **No HDMI
picture**. The other input can stay locked and available for sampling.

On HDMI 5 the converter's input read counts only after the guest has
consumed the complete timing reply. The header and payload may arrive
in separate transfers. A skipped byte, an abandoned transfer or a new
lock cannot establish a fresh reading. The status packet has its own
read indicator.

In **Hardware → Checks**, select an HDMI input. **Current signal** samples
the test pattern connected under **Ports** without switching inputs. Allow
the receiver to lock and collect at least 250 ms of virtual timing first.
This is the only check available with CPU engines running or paused.

The hardware bench also offers four automatic checks. Each uses generated
8-bit SDR charts on one port at a time.

| Check | Coverage |
| --- | --- |
| Quick check | Eight signals including interlaced, fractional, 120 Hz and UHD timings |
| All timings | One encoding per timing and rate in the port's generator |
| Color sampling | RGB and the available YCbCr formats at selected resolutions |
| All formats | Every timing, rate and encoding combination in the port's generator |

The bench sends the input key, unplugs each source, waits for the receiver
to release it, then advances the virtual clock until it has a measurement
or times out. **Stop check** and normal completion both restore the original
connector and input. Audio settings are left in place. The result list
retains measurements only for the current run.

Each result compares clock lock, receiver readback, routing, vertical rate
and the native chart's color detail before desktop scaling. HDMI 1–4 also
check the AVI InfoFrame. HDMI 5 checks the converter status read instead.
Rates describe fields per second for interlaced signals. RGB and YCbCr
4:4:4 both preserve full color detail.

The EDID line is independent. A forced signal can pass the virtual circuit
even when its EDID omits that format. A passing result does not establish
firmware acceptance, physical panel support, HDR or protected playback.

## Stereo test

On the bench or while the CPU demo shows the diamond, open **Hardware →
Ports**. Connect **Test pattern** on any HDMI port, choose **Audio** and
press **Select HDMI**. After the picture appears, **Play stereo test**
plays 400 Hz on the left, 600 Hz on the right, then both. Each step
lasts one host second, regardless of the guest clock divisor. **Stop
stereo test**, mute, pause, standby or changing the source stops playback.
Unmuting or resuming leaves playback off.

The test needs a routed picture, a valid audio reading and an active
amplifier. The HDMI generator itself carries silence. The tones come
from the bench driver or the original AV test program. Local cards
cannot use this output.
The test does not emulate the stock audio decoder, DSP or speakers.

In the CPU demo the display processor sends the selected channel and
format to AV mailbox 0. The AV core handles interrupt 4 and builds
10 ms of signed stereo samples at 32, 44.1 or 48 kHz.

- On HDMI 1–4 the receiver supplies the PCM clock and audio packet.
  The loop retains the selected 16, 20 or 24 bits in 32-bit words.
- On HDMI 5 the ARM program reads the converter over I²C. Its reply
  reports only whole kHz. Of the three generated rates, only 44.1 kHz
  reports 44. The test always uses 16-bit samples here. Selecting
  silence or unplugging HDMI 5 stops the test even when the main
  receiver continues to read audio from another source.

**Board → HDMI capture** shows the loop size and AV mailbox count.
The AV core starts a 10 ms timer to count blocks at the chosen rate. Turning audio
off or unplugging stops this timer, clears any last interrupt and
invalidates the old loop. The display processor's own 10 ms timer keeps
running independently of HDMI and the panel frame clock.

Qt Multimedia opens the default host output only on request. The
desktop converts the test to 16-bit stereo, resampling the loop if
needed. Volume and mute follow the channel and master settings in
[TAS5707 tables 9–14](https://www.ti.com/lit/ds/symlink/tas5707.pdf#page=39).
The test suppresses reserved settings and limits peaks to −18 dBFS.
At the demo's initial volume they are about −30 dBFS. The remote's
0–100 meter scales the valid master control range. The lowest gain
reads 1. One press down selects master mute (0) and a press up returns
to 1. The separate **Mute** button preserves the volume setting.

## Startup and scanout

The CPU demo exercises the mixer's two frame sources and their shared
interrupt. The test program reads the status of IRQ 116 at the ARM
distributor and CPU interface. Its first primary flip completes while the
line is masked. The distributor reports a pending edge, the CPU interface
reports no eligible interrupt, and unmasking makes the interrupt available
for acknowledgment. The emulator leaves the mask under guest control.
This test establishes the order of events in the synthetic program.
Other firmware can use a different order.

The display MIPS also programs the panel and services its own interrupts.
**Display timing** shows panel boundaries and successful clears separately.
If a flag remains set across several boundaries the guest can clear it
once. The panel clock starts independently of the ARM mixer. Neither
interrupt count measures how fast a TV application renders.

The CPU viewer checks the converter and direct display paths at each
completed switch. The direct path can target 1080p or 4K with a 1080p
source. The startup plane uses 480 × 270 pixels from the running guest,
centered over one quarter of the panel width and height. No startup artwork
is included in the source tree.

The viewer checks both switch counters around the whole pair of layers.
A change during a read keeps the preceding frame until a stable pair is
available. The CPU viewer maps the graphics pool read-only and compares
the bytes at each selected address twice. It can reuse an unchanged
image while still picking up edits made without a flip.
Turning both planes off clears the graphics. Run
`python3 -m unittest tests.test_scanout` to exercise these cases in
anonymous memory.

The status line describes the last stable graphics pair. A transparent
page can flip successfully while leaving the input or a solid converter
color visible. **Black overlay** and **Black primary** mean every pixel
of the indicated 1080p page is opaque black. For example, **Black overlay
covers green fill** explains why the converter reports green while the
screen looks black. Screen power blanks the entire panel. The **Board monitor**
shows C52 time, watchdog requests seen by the controller, primary and
overlay flip counts, GPU passes and clears. A rejected GPU submission is
counted under the stage that declined it. These are device observations.
They cannot confirm that an OS service started.

### Antialiased solid fills

The software GPU can reuse edge coverage across an axis-aligned rectangle
when each edge distance varies along just one axis. It checks both
triangles, the pixel centers inside the scissor and the precision of the
coverage calculation. A possible change in the rounded weight sends the
draw through the triangle renderer. Each row still blends against its
own destination pixels. The raster checks compare both paths with both
diagonals, fractional edges, clipping and color masks.

### Local boot observations

These runs used the public engines and desktop, a disposable card
and the M60-D1 panel converter. Unless stated otherwise the clock ran
at half speed (`--clock-divisor 2`). No TV, network or account was
connected. Each run started all processors from reset.

**Unprovisioned stock installation.** A card with an empty factory
filesystem and the original services ran for 114 host seconds.
The C52 advanced about 57 seconds. The application
sent five watchdog requests. The viewer followed red, green, blue, black
and white fills, eight primary flips and one overlay flip. Both sampled
1080p layers were transparent. The setup wizard did not appear during
this observation.

In a longer run with the M60-D1 converter and an HDMI 1 test pattern,
the stock installation read the 1080p timing, audio packet and PCM
clock counters. The chart never reached the panel. The viewer showed
color fills and transparent graphics again. An IR Power press at about
190 host seconds led to C52-only standby at 223 seconds. The last
storage sample showed 392,791 read operations, 92,142 writes and no
reported transfer errors. The original compressed card was unchanged.

With 1080p60 sources on HDMI 1 and HDMI 5, the guest read both sets of
timings. Just after an HDMI 1 key press, every pixel on the 1080p overlay
turned opaque black for about six host seconds while the converter
reported red. The overlay then became transparent. After an HDMI 5 key
press the converter selected that path but kept the video covered.
Neither chart nor the setup wizard appeared before standby. No GPU passes
or rejections were observed.

In a repeat with both cables connected, the guest configured 24-bit
left-justified audio and completed oscillator trim. The amplifier briefly
left shutdown. At the last reading before standby both channels were
soft-muted and shutdown was asserted. All 33 amplifier data writes had
completed with no rejected transfers. This run showed control activity
only. The stock audio stream remains unimplemented.

At normal speed with no HDMI source, the controller dropped main power
after 67 host seconds, before the first application watchdog request.
A cold boot on that same working card ran for 245 seconds and reached
37 watchdog requests. The AV processor consumed over 111,000 replies on
its second register port. The viewer still showed solid colors and
transparent layers. There were no GPU passes or rejections. An IR Power
press returned the board to standby. The original card was unchanged.
The first boot had written to the working card before losing power, so
this comparison does not isolate the effect of clock speed.

**Prepared offline checkpoint.** A separate private fixture had already
completed factory initialization and used only its internal listener.
The language screen appeared after 103 host seconds. The guest pixels
and the composed window both showed English, Español after Right and
English again after Left. The virtual IR transmitter sent two commands.
The GPU completed 184 drawing passes and six clears with no reported
rejections. The run ended before selecting a language.

The initial disk state and service configuration differed. These runs
cannot isolate the cause of the stock startup delay. Neither image is
distributed. Use `make check-boot` for the reproducible CPU and scanout
check with generated graphics.

## Adding a TV model

The [model registry](../sim/profile.py) connects a TV name to its
[hardware backend](../sim/backends.py), eMMC layout, external USB buses
and update format. Firmware
versions belong in the user's library. A new version for the same board
does not need its own profile.

1. Identify the manufacturer, model, board revision and actual components.
   Record which details are measured and which are estimates. Keep serial
   numbers, identifiers, device data and firmware out of submissions.
2. Match the boot path and device models to the board. Reuse a backend
   only where the processor, memory map and peripherals agree. Provide
   separate support for different hardware.
3. Test with original synthetic images and observable results. Check a
   cold start, display, controls, standby, wake and removable media
   independently. Document unsupported functions.
4. Register the model with a unique code, add it to the supported TV table and describe its
   compatible image layouts. Keep the desktop, installer and firmware
   library shared across models.

The model selector switches benches before a guest starts. A running
guest keeps its hardware until the session ends. Use
`python3 -B -m tests.desktop_check --profiles` for a short visible
switching test with temporary profiles. It checks that an unavailable
backend leaves the current bench intact.

## Implementation

- [Device models and CPU integration](../hardware/)
- [Hardware bench driver](../native/bench.c)
- [CPU startup, release and power transitions](../sim/machine.py)
- [Virtual inputs and the Qt desktop](../sim/desktop.py)
- [Synthetic fixtures](../tests/)
