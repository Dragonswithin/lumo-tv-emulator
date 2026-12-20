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
it. On the bench, disconnecting retires the previous sample and counts
even if the sensor is reattached before the next tick. Adjusting the
slider leaves the previous sample visible until a new pair is read.
No physical calibration or automatic brightness curve is assumed.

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
| Network | Virtual adapter state and frame counters when an uplink is configured. |
| Model limits | Analog and optical plug states and the limits of the signal and boot checks. |

The display and application processors have independent clock origins.
The mask, flip and unmask times all use the ARM clock. The flip time has
millisecond resolution. **Unmask to ack** uses nanosecond samples from the
ARM clock, displayed in microseconds. **New IRQ rises** counts rising edges
between the first unmask and its first CPU acknowledgment. A zero means
the CPU acknowledged the line before another rise. It does not identify
the original source. If the timestamps change during a read, the monitor
waits for a consistent sample before showing the delay. Older engines
only give whole milliseconds. Several
source raises can share one interrupt. The I²C list cannot confirm which
devices exist on a physical set.

**First masked interval** compares the counters at the first disable and
re-enable of IRQ 116. The duration uses the ARM clock. **Still pending**
counts mixer pulses with at least one enabled source already pending.
**Still latched** counts panel boundaries with a flag still set. Panel
counts come from the display processor and can change during a sample.
The two HDMI readings describe clock lock or a matching timing read at
each endpoint. **Masked IRQ samples** counts rising edges of IRQ 116
during the interval. For each HDMI input it counts the edges where
the receiver reported lock and the subset where its last timing read
matched the current signal. HDMI 1–4 share a receiver. HDMI 5 can
contribute to the same pulse independently. A single timing read can
match many pulses. Activity between pulses can go unobserved. The report
appears after unmask and stays fixed until the ARM restarts. Older
engines can lack the pulse samples.

**Standby controller** remains live when the main processors stop.
**Stops** counts supply drops or reset assertions. **Restarts** counts
subsequent resets released with the supply on. A new cold boot replaces
the C52 and resets its counters. **Last boot** retains the previous stop.
The instruction count shows the low 32 bits and can wrap on a long run.
Recent events shows changes in the stop, release and watchdog counters.
The main processors restart only when the latest release balances the
stop count, including changes during processor teardown.
The clock and ADC counts can help distinguish a running controller from
a stalled one.

Mailbox counts cover ARM request and acknowledgment transitions and
C52 reply and interrupt pulses. They exclude the message contents.
**Watchdog req.** counts application watchdog requests delivered to
the C52. A request alone cannot establish that the C52 accepted it or
explain a later power loss.

**Stop signal** gives the first falling edge of supply or reset release
while the main processors were running. Both can fall in the same
controller instruction. The controller must see both high for 200,000
consecutive instructions to report a restart. The timestamps are in C52
seconds at 138,240,000 ticks per second. **Request to stop** uses only a
request from that power interval. The request counter is cumulative over
standby. **Stopped boot** retains the count and first request time from
the most recent stop. **Running boot** starts over on release. A late
mailbox delivery during standby only adds to the lifetime total. Times
refer to the same C52 clock across a warm restart. Older engines can omit
the per-boot breakdown. A warm restart retains the C52 and working card.
Cold boot also replaces the controller, with the same working card.
Neither simulates a measured AC discharge curve.

**Storage** samples the ARM engine over its private monitor about once
per host second. Counts start over on each main processor launch. Standby
keeps the last sample, which can miss the final transfers before shutdown.
The reset ROM's first twelve sectors are outside the counts. An eMMC
operation can transfer one sector or a whole buffered page. The totals
exclude RPMB transactions and say nothing about the contents of the card
or whether an update succeeded. Older engines can report zero transfers
throughout a boot. Rebuild with `make engines` to enable the counters.

USB read operations, bytes and errors belong to the drive backend.
Moving a drive between ports can carry those counts with it. **This
insertion** starts over on attachment or main processor launch. It counts
successful USB mass-storage READ commands with no residual data, using
the layout recorded when the emulator created the FAT32 medium. It
excludes inquiries, capacity checks and short or failed transfers.

**MBR** and **root** count bytes overlapping the partition sector and
root cluster. **Payload** and **Selector** count overlaps with the UTV
and selector. The sample drive labels these **Chart** and **Text**.
Cluster padding is excluded. Rereads count again. **Distinct** counts
each byte once, including reads beyond a gap. **Prefix** counts contiguous
bytes from the start of a file. It catches up with earlier reads when a
gap closes. Without a distinct count the prefix is a lower bound. One read
can span multiple regions. A read can reflect prefetch and cannot prove a
file was parsed, accepted or installed. The observer exports no names
or contents. Older engines omit the insertion report.

**Network** reports optional uplinks. The [offline Ethernet check](BUILD.md#network-uplink)
puts a generated ARM program on one side of the virtual adapter and a
test fixture on the other. With just the normal summary enabled,
transmit completion appears in the DMA status while IRQ 61 stays masked.
After enabling the individual sources, the ARM acknowledges that pending
transmit and then a separate receive interrupt. The check compares frame
bytes, the wrap of both one-entry rings and the loss of carrier. It does
not exercise DHCP, external delivery or the stock driver.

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
**Placeholders** counts known-size replies filled with zeros because
their data model is missing. An intentional no-signal reply is separate.
**Watchdog polls** refers to the converter's free-running byte counter.
The C52 watchdog has its own report. **Main requests** and **HDMI 5
requests** count recognized source selections. **Timing reads** and
**Signal reads** count complete HDMI 5 timing and status replies consumed
from the FIFO with a stable signal. A request alone leaves both unchanged.
The C52 panel bus counters continue through
standby and reset on a cold boot. The dimming SPI model counts transfers
without simulating the brightness of individual LEDs. It cannot program
the converter over the missing secondary SPI interface.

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
Closing the session clears the list. New unanswered I²C requests are grouped
by bus, address and direction (W or R). Repeated requests to the same
target stay in the counters. Each event lists up to four new combinations.

**Session → Pause** waits for each QEMU instance to stop and for the
C52 to acknowledge a clock hold between instruction batches. A failed
pause releases the clocks in reverse order. If the emulator cannot
confirm recovery it stops the session. Virtual standby is a separate
hardware transition that leaves the C52 running.

### Comparing HDMI 5 layers

In CPU mode, **Hardware → Board → Recent events** reports the primary and overlay
separately when HDMI 1 or 5 is routed under a clear video cover. For example,
**Primary graphics · Black overlay** means the primary contains nontransparent
pixels while the full overlay is opaque black. This describes buffer contents
even when the overlay is hidden. **Overlay clear** means every alpha byte is zero. **Overlay
off** means no secondary slot is latched. The 1∶1 source view skips graphics.

The desktop draws the source, primary and then overlay. The saved profile
488 driver sets local OSD1 bit 2 at `0xf9540840` and global bit 25 at
`0xf9541800` to show plane 1. It clears them in reverse order to hide it.
The emulator reads their mirrors at `0x09540840` and `0x09541800`.
For the full-size converter overlay, **gate on** means both bits are set.
After observing that state, **gate off** hides the layer when both clear,
even without a buffer switch. Initial zeros (**unknown**) and inconsistent
bits (**mixed**) leave the overlay visible. This rule leaves the startup
logo and direct path unchanged. Black pixels keep their original alpha.

**Overlay writes** counts writes by the ARM, display and AV processors
that touch the byte containing either gate, including repeated values.
**Both on/off** counts writes that complete the matching pair, using the
other bit sampled just before the write. Concurrent processor writes can
race. **With full overlay latched** restricts both counts to times when
the full-size secondary surface is selected. The counts start over with the
main processors and include transitions too brief for the desktop to sample.
They describe register activity only and never control the preview. Older
engines without this report omit the section.

The matching group 215 installation's graphics driver maps planes 0, 1
and 2 to the direct primary, secondary and converter primary respectively.
**Panel output** reports the global request at bit 24 plus the plane ID
and local bit 2 at offset `+0x40`. Source select comes from bits 2–1 at
`+0x2c`. The inside alpha enable is bit 10 at `+0x28`. The shared outside
alpha enable at `0xf9560034` uses bit 12 plus the source selector. Plane 2
can use another blender, so its reading omits the outside enable.

An opacity byte at `+0x64` can survive disabling the override. The report
uses it only while bit 25 at `+0x34` is set. These are driver requests
observed in the register mirror. The stock library's request to put an
OSD on top has no matching handler in the inspected driver dispatch.
There is no verified priority or global blend equation for the viewer.
It retains the existing draw order and pixel alpha.

The saved HDMI 5 comparison showed transparent and opaque black pixels
at the same secondary address, descriptor and switch count. It lacked
the global word. The control sequence is a driver-based inference.
That comparison cannot establish whether the overlay should have been
hidden or whether the stock mixer changed priority or opacity.

To compare input history, keep the same source format and compare a first
visit to HDMI 5 with a return via HDMI 1. The observer requires two agreeing
captures. It reports changes in layer classification and sampled mixer words,
including a new reading after leaving and returning. For the same source
format it compares against the preceding report on that port in this boot.
The flip count, buffer address and descriptor refer to the secondary plane.
Pixels can change in place while all three stay fixed.

Mixer offsets are hexadecimal, relative to the emulator's VBlender block
at `0xf9541800`. The observer compares the first 256 bytes of the host
register mirror except the interrupt control and status words at `+0c`
and `+20`. The timeline shows up to six changed offsets and omits raw
values and addresses. A difference alone cannot identify a layer enable,
priority or global alpha control. Short transitions can escape sampling.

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

The format tooltip and **HDMI capture** show the generated 8-bit SDR
character rate and a separate 10-bit bandwidth calculation. RGB and
4:4:4 require five quarters of the 8-bit rate at 10 bits. 4:2:0 halves
the corresponding RGB rate. 4:2:2 uses fixed packing. The check combines
the timing list, encoding, applicable deep-color bits, EDID clock limit
and SCDC availability above 340 MHz. It retains fractional clocks until
display. PQ and HLG transfer declarations and static metadata type 1 are
independent sink flags. None of these checks generates a deep-color
waveform or measures HDR output.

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
**Post-mask ack** is the first CPU acknowledgment after the first
unmask and before another mask. The delay uses the ARM virtual clock.
A prior acknowledgment can appear separately under **First CPU ack**.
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
When either plane or its controls change mid-copy the status line says
which sample is pending and the viewer keeps the preceding stable frame.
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
overlay flip counts, GPU passes and clears. The separate 2D totals count
completed and rejected blits, including fills. A rejected GPU submission is
counted under the stage that declined it. These are device observations.
They cannot confirm that an OS service started.

The 488 2D model clips signed, unscaled straight-ARGB menu images and A8
glyphs together with their source coordinates. It validates the complete
source even for a fully hidden draw. The scaler accepts an interior
crop of a padded image and clamps filter taps at the crop edges.
Overlap checks use the sampled rows
of copies, glyphs and scaled images. Disjoint row padding is safe to share.
True overlaps, unsupported formats and out-of-range images still fail.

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

### Fresh installation comparisons

The following series used separate disposable copies of the public group
215 installation of 11.0.120.1-1, before factory filesystem setup. The
direct profile uses converter ID 255. The M60-D1 profile uses ID 39 and
its speaker setting. Both kept the original services. Each boot started
in the offline desktop with no USB drive, HDMI source or ambient sensor.
These are emulator observations. The two profiles differ in more than
one board setting.

| Profile | Divisor | First mask | First primary flip | First unmask | Masked pulses | Unmask to CPU ack | New rises | C52 outcome |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Direct A | 2 | 8.133 s | 36.133 s | 36.118 s | 1,571 | same ms | — | Stopped, 0 requests |
| Direct B | 2 | 9.500 s | 27.950 s | 27.947 s | 1,031 | 15.950 µs | 0 | Reset asserted at 54.270 s, 0 requests |
| Direct C | 2 | 11.151 s | 26.350 s | 26.342 s | 857 | 13.040 µs | 0 | Running at 108.427 s, 12 requests |
| Direct A | 4 | 4.200 s | 15.166 s | 15.157 s | 633 | same ms | — | Running at 79.788 s, 9 requests |
| Converter | 2 | 9.750 s | 23.700 s | 23.846 s | 814 | 13,032.729 µs | 1 | Running at 79.424 s, 6 requests |
| Converter | 4 | 4.283 s | 15.150 s | 15.233 s | 638 | 7.585 µs | 0 | Running at 79.844 s, 9 requests |

Mask, flip and unmask are absolute ARM clock readings. **Same ms** marks
the earlier counter format. Direct B is the first run here with a C52
stop signal report. Direct C used Qt offscreen at lower host priority.
It sent its first request at 51.000 controller seconds. The first flip
came after unmask on all four direct boots and during the mask on both
converter boots. These small samples
span successive emulator builds. They show ordering and timing variation
without identifying a timeout, the reason for a reset or the correct
hardware refresh rate. None reached the language wizard.

**Controller across a restart.** A separate offscreen converter run at
divisor 1 used no sources, sensor or remote input. At 76.144 C52 seconds
the controller asserted reset. Only the controller remained running until
it reported a settled release at 78.740 s. The ARM and both media
processors started again. The controller asserted reset a second time at
138.221 s. The same controller counted two stops, one restart and zero
application watchdog requests in either boot. These signals establish
the virtual reset sequence. They do not identify the cause of either
stop or show what would happen after removing AC power.

**Two connected inputs.** Two further fresh converter boots used 1080p60
RGB charts, silent 48 kHz 24-bit PCM on HDMI 1 and 5 and the optional
sensor set to 2,748. The virtual remote sent HDMI 1, HDMI 5, Menu, Exit,
HDMI 1 and HDMI 5 at ten-second controller intervals after three application
watchdog requests. Both receivers were sampled. The main receiver read
the InfoFrame, N/CTS, channel rate and rate detector. Both runs showed
red, green, blue, black and white video covers and transparent graphics.
Neither produced a stable chart under a clear cover. These observations
cannot resolve the separate report of a black overlay over live HDMI 5.

At divisor 2 the controller reached 129.862 s with 17 requests. The sensor
completed 85 samples. At divisor 4 the guest supplied a 300 MHz EDID limit
on all five ports. For VIC 97 the only 8-bit offer in the generator was
4:2:0. HDMI 1–4 declared PQ, HLG and static metadata type 1. HDMI 5
declared none of those three. No port declared 10-bit 4:2:0. This is
one startup configuration, with no change to the TV's UHD color setting.

The divisor 4 run reached 119.912 C52 seconds with 16 requests and 81
complete sensor samples. Its converter report counted two selections
of each path, 18 complete HDMI 5 timing reads, zero complete HDMI 5
signal status reads and 20 placeholder replies. The available status
contained 48 kHz. There is no confirmation of a guest read of that rate.
Both runs ended with the amplifier shut down and both channels muted.
The sensor returned the selected value on both runs. Both also logged
[unanswered starts at i2c-1 address `0x4c`](#unanswered-address-0x4c).
No physical sensor, port or panel behavior was measured.

**UHD comparison.** With the same shortcuts and sensor at divisor 2, both
inputs sent VIC 97 (3840 × 2160 at 60 Hz, 8-bit 4:2:0). The main receiver
and HDMI 5 were sampled. After 129.729 C52 seconds there were 16 watchdog
requests, 77 sensor samples, 16 complete converter timing reads, no
complete signal status reads and no routed picture. The primary flipped
eight times and the overlay twice. The ARM wrote the global and local
gate bytes 21 and seven times respectively, without an observed transition
into both-on. The HDMI 5 signal rate was available to read. This test
cannot establish stock UHD display or HDR playback.

**1080p without the sensor.** At divisor 2, the display MIPS completed
one enable and one disable before a full overlay was latched. With the
full overlay selected, the ARM touched the global byte three times and
the local byte five times. Neither processor completed a transition into
both-on during that period. The AV processor touched neither byte.

At 82.047 C52 seconds the overlay was transparent. At 82.199 s it was
opaque black with the same flip count. Both gate bits were low in both
samples. The inside alpha request was on and opacity override was off.
At 84.850 s the overlay was transparent again after a flip. The converter
requested a white fill throughout those three samples. There was no
routed HDMI picture. The first HDMI 1 shortcut was queued at the first
sample. The viewer had not counted its transmission by the second. This does
not establish what caused the change or which layer was visible on a TV.

The run ended after 129.747 C52 seconds and five shortcuts, before the
final return to HDMI 5. Both receiver counters indicated 60 Hz. Unanswered
write-direction STARTs included 136 at i2c-1 address `0x44` and 12 at
`0x4c`. The second address appeared with and without the optional sensor.

**Ambient light, no sources.** A fresh divisor 2 converter run started
at 2,748 raw counts. After the 10th, 25th and 40th complete sensor sample
the slider moved to 0, 4,095 and 2,748. The guest read back each value.
At 131.851 C52 seconds the sensor had completed 72 samples and rejected
none. There were no unanswered I²C starts. The C52 panel bus stayed at
seven writes across all changes, and the dimming SPI count stayed at zero.
The stock auto-brightness setting was unknown. This run establishes no
relationship between raw counts and brightness.

During the first 20.707 s IRQ mask the mixer counted 1,165 boundaries
and 77 skipped boundaries. All 1,165 pulses had a pending source.
The display processor reported 1,242 panel boundaries and 1,242 clears.
Neither receiver reported lock at mask or unmask. The first primary
flip preceded unmask by about 91 ms. The CPU accepted IRQ 116 after
15.374 µs, before another rise.

**Two sources, offscreen.** At divisor 2 with both 1080p charts and
the sensor attached, the first mask lasted 15.250 s. The mixer counted
872 processed and 43 skipped boundaries. The panel counted 915 edges
and 915 clears. Both endpoint samples showed no receiver lock. The first
post-mask CPU acknowledgment took 7.915 µs with zero intervening rises.
The C52 asserted reset at 64.699 s before any watchdog request, sensor
sample or remote input. The Qt run used software rendering and a lower
host scheduling priority. This single observation cannot isolate the
effect of either host setting.

**Per-pulse comparison.** A later offscreen build also sampled both
receivers at every IRQ 116 rise during the first explicit mask. A fresh
converter boot at divisor 2 had an HDMI 1 chart connected from launch
and no remote input during this interval. The ARM masked the line for
21.335 s. The mixer recorded 1,154 boundaries and 126 skips. The display
processor counted 1,281 panel boundaries and clears. Neither receiver
showed lock at either endpoint or on any of the 1,154 masked rises. The
CPU acknowledged the line 11.983 µs after unmask, before another rise.
This observation cannot establish a continuous absence of lock or
explain why the guest masked the line.

### Unanswered address 0x4c

The public group 215 build of 11.0.120.1-1 includes a possible match.
The `PS8409_Initialize` function in `/system/bin/plfApp` accepts address bytes
`0x98` and `0x99`. Its read and write helpers shift the selected byte
right by one, giving the same seven-bit address `0x4c`. The bus table
includes `i2c-0` and `i2c-1`. The same driver has a function for
checking HDMI clock stability.

For a closer comparison, each offscreen run started with a fresh
converter card, divisor 2 and the JSA1130 fixed at 2,748. The same
HDMI 1, HDMI 5, Menu, Exit, HDMI 1 and HDMI 5 sequence began after
three application watchdog requests. The transmitter count measures
commands sent, without implying the stock app processed them.
The charts supplied 1080p60 RGB and silent 48 kHz, 24-bit PCM.

| Connected source | C52 end | Watchdog requests | Commands sent | Receiver timing sampled | i2c-1 `0x4c` W/R starts |
| --- | ---: | ---: | ---: | --- | ---: |
| None | 151.873 s | 22 | 6 | Neither | 0/0 |
| HDMI 1 chart | 151.867 s | 21 | 6 | Main only | 15/0 |
| HDMI 5 chart, first attempt | Reset at 72.629 s | 0 | 0 | Neither | 0/0 |
| HDMI 5 chart, repeat | 151.838 s | 16 | 6 | Converter only | 0/0 |
| HDMI 1, 5 V only | 151.710 s | 14 | 6 | Neither | 44/0 |

With only HDMI 1 connected, six attempts appeared at 51.637–56.320 C52
seconds and nine more at 91.776–95.782 s. The transmitter counted HDMI 1
at 51.184 and 91.398 s. Several attempts appeared while the main receiver
reported no clock. Those are host samples of the controller clock and
counter changes. The early reset on the first HDMI 5 run prevented the
comparison sequence from starting. On the repeat, the guest consumed
six complete HDMI 5 timing replies and no complete signal status reply.

The HDMI 1 test plug supplied cable power without a video clock or
audio. The counter increased by 23 between 87.712 and 98.858 s, then
by 21 between 130.575 and 140.651 s. The two HDMI 1 transmissions were
at 86.955 and 127.015 s. No active HDMI picture was observed in any
of these runs. In this sample, attempts occurred with HDMI 1 powered
even without a timing read. HDMI 5 alone did not reproduce them.

In the later per-pulse build, the HDMI 1 chart was present from launch.
At 109.533 C52 seconds the guest had made nine application watchdog
requests. There had been no remote transmission, matching receiver
timing read or unanswered I²C START. The transmitter counted HDMI 1
at 110.366 s. The first unanswered START appeared at 111.273 s and
the first matching main timing read at 114.228 s. These observations
associate the requests with selection in this run. They do not establish
which component initiated them.

The [I²C model](../hardware/lumo-i2c.h) records a START with no responder
and returns a negative acknowledgment. A write-direction START could
also begin a register read that never reaches its read phase. These
counters cannot identify the calling driver. The address match alone
does not establish that the M60-D1 uses this part. There is no emulated
responder at this address.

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
