# Hardware coverage

The emulator uses a shared desktop and a registry of TV hardware profiles.
The first profile models the SX7A 488 board of the VIZIO M60-D1.
Register behavior is an approximation. A guest request or a positive result
from the synthetic driver is insufficient evidence of physical TV support.

| Component | What is modeled | Limits |
| --- | --- | --- |
| CPU and storage | Four Cortex-A9 cores, memory banks, interrupts, timers, SDHCI and eMMC transfers | The boot handoff models the first twelve sectors. Cycle accuracy and complete OS boot remain unverified. |
| Media processors | Separate MIPS display and AV processors with shared RAM and register windows, three [video decoders](#video-decoding-and-scan-out) backed by FFmpeg, PCM sound in and out and the [optical output](#optical-output) | Several older codecs and broadcast input are missing. No protected playback. |
| Controller | C52 code uploaded by the guest on a [core of its own](#standby-controller), keypad ladders, IR waveforms, power events and panel signals | The bench directly samples the device models. It does not execute the C52 program. |
| Graphics | 2D operations, the parts of the Utgard graphics pipeline that the [stock interface and apps](STARTUP.md#stock-features) use, plane flips and timing | No function calls in pixel programs, which the stock compiler never makes. A chart does not exercise the entire GPU. |
| HDMI 1–4 | Shared receiver, cable sensing, timing, AVI packets, the [HDMI 1 retimer](#hdmi-1-retimer), [late lines](#green-bars-without-game-low-latency), sound status and a [test tone](#hdmi-sound) in PCM, AC-3 or E-AC-3 | One receiver can lock at a time. Synthetic EDID and source choices may exceed real support. |
| HDMI 5 | Separate converter and status path, with the same test tone | Reports sampled rates in whole kHz. No bit-depth readback. |
| HDMI-CEC | The [wire](#hdmi-cec-wire) on the controller's pin, with a virtual playback device or sound bar at any HDMI socket. The stock software finds and controls both | That the [audio return channel](#optical-output) carries the optical signal is inferred. Needs CPU mode. |
| Light sensor and amplifier | Optional JSA1130 I²C transactions, TAS5707 controls, mute and a stereo test | Raw light counts have no lux calibration. The meter scales a register. |
| Panel backlight | [Overall brightness](#panel-backlight) from the level, picture mode, light sensor, HDR state and Clear Action, and the panel's off state. [Local dimming](#panel-backlight) in 64 zones. The viewer dims with both | How the hardware measures the picture is not known. No extra current for HDR peaks. |
| Other connectors | Component, composite, line audio and optical cable state. A card's [optical sound](#optical-output) can be recorded | No analog waveforms. |
| USB | Two external ports with read-only FAT32 sample and update drives in CPU mode | Provisional socket order. The stock player [plays files from a drive](STARTUP.md#usb-media). The updater was not tried. |
| Networking and Bluetooth | Ethernet and WLAN device logic, internal USB radio, synthetic Bluetooth controller fixtures and an optional per-session [IPv4 uplink](BUILD.md#network-uplink) | Offline by default. The uplink reaches only public IPv4 through user-mode NAT. No physical Bluetooth. A phone cannot [pair or cast](STARTUP.md#phones-cast-and-bluetooth) through it. |

## Speed of the main processor

A program that mostly computes runs about 2.5 times as fast here as on the
TV: a checksum over the same file took 0.085 s in the emulator and 0.21 s on
the TV, whose main processor runs at 800 MHz. The emulator does not slow it
down, so an animation that is smooth here can stutter on the TV.

Lumo TV was timed once on the TV against the emulator. These also differ:

| Action | TV | Emulator |
| --- | --- | --- |
| One 64-bit write to the memory of the screen layer | 150 ns, so about 155 ms for a full 1080p page by calculation | 11 to 13 ns |
| Most calls to the display and AV processors | 0.2 to 0.5 ms | 20 to 40 ms |

A few calls take long on the TV as well: choosing the main source up to
616 ms, Game Low Latency 270 ms, and stopping or connecting sound 16 to
31 ms.

## Reading the bench

**Signal locked** means the receiver sees a stable source. The chart is a
second observation, taken only once that signal has been sampled and routed.
The chart has SDR levels, also when its source
[announces HDR](#signal-formats). It can show color sampling and geometry without
claiming HDR, HDCP, panel calibration or full-rate OS rendering.

**IR ready** describes the local transmitter. The bench handles discrete HDMI
selection, Input cycling, power, volume, mute, screen blanking and Exit.
Other keys can exercise transmission and edge counting. The bench cannot
launch apps or run reset or setup flows. Those behaviors require guest software.

The monitor under **Hardware → Board** shows the two ADC channels, the most recent infrared edge
count, light readback when attached and the amplifier register when available.
Bench samples come from a test driver. With a local card the guest controls
the receiver and other devices.

**Front light** follows port 1 pin 0 of the controller. The stock software
lights it while Screen Off is active and during the start. The pin was found
by watching that, not on a TV. The light's brightness is not read.

Use the **Board monitor** selector to inspect one group at a time. Pausing
a guest keeps the readings available. After the first main board power
loss, switch between **Live** and **Last boot**. The latter holds the
readings just before the emulator cleared the main board. **C52 stop**
shows the controller time when it asserted reset or cut the supply.
It is unavailable if that stop cannot be matched to the saved boot.
**Scaled host** shows when the desktop observed the stop on its
session clock. The clock excludes pauses and applies each boot's
speed setting to elapsed host time. It can run well ahead of the
controller under load. A wake or cold boot preserves this report
until the next power loss.
The app keeps only one report in memory and discards it at session end.

**Recent events** stays live. In CPU mode each line uses the C52
time when the desktop observed the change, rounded to milliseconds.
Several changes can appear in one poll. **Start** marks observations
before the first controller tick. A cold boot restarts that clock.
The hardware bench uses its own elapsed time.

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
| Startup timing | First primary and full overlay frames, valid EDIDs, receiver locks, timing reads and routes on the ARM and C52 clocks. Includes the controller's watchdog requests for this boot. |
| Display timing | Mixer and panel boundaries, rates of the processor, the panel and both mixer parts, skipped edges, IRQ 116, source raises and clears, and CPU acknowledgments. |
| ARM interrupts | How often the ARM cores accepted each interrupt line since the boot, with the board's time. |
| Media processors | Interrupt raises, timer events and clears, mailbox reads and clears, and the three AV register ports. |
| Graphics | Completed passes, clears, rectangle and triangle groups, general shader usage and rejection counts per stage. |
| Panel output | Latched graphics slots, HDMI routing, video cover, the source's color format, [backlight](#panel-backlight), [picture settings](#picture-settings), converter traffic, C52 panel bus and dimming SPI counts. |
| HDMI capture | Receiver lock, guest reads, panel route, vertical rate, sampled edges, interrupt posts and clears. Includes PCM format and read status on HDMI 1–4. |
| HDMI-CEC | The virtual devices with their addresses and states, counts from the wire and the last 16 messages by name. |
| Amplifier | TAS5707 gain, mute, shutdown, serial format, oscillator trim and transfer counts. |
| Sound processing | The stages of the audio processor before the speakers and the optical PCM, in the order of the sound, with their settings. |
| Optical output | What leaves the socket: format, rate and level. Also the AV core's bursts, the channel status and the audio processor's registers. |
| I²C devices | Sensor counts, amplifier controls, plus bus, address and direction for requests with no virtual responder. |
| Network | Virtual adapter state and frame counters when an uplink is configured. |
| Model limits | Plug states of the analog connectors, on the bench also of the optical one, and the limits of the signal and boot checks. |

**Startup timing** records the first serviced ARM mixer boundary with each
condition present. The full overlay entry excludes the small logo.
**EDID** marks the first valid profile with DDC enabled on the same
main receiver channel, or a valid converter profile on HDMI 5. It can
appear without a cable. On a warm restart a profile can already be
present at the first mixer boundary. Older engines can omit these rows.
A lock requires the current virtual source and cable. A read must match
that lock. A route also requires the corresponding converter path and
active input. A solid video fill or graphics can still cover a route.
Each row stays fixed until the main processors restart, including across
input changes. Multiple events can first appear on the same edge.
Activity between edges can go unobserved.

The ARM column uses the virtual time at that boundary. The C52 column
uses the controller's most recent batch of simulated instructions.
A dash means no published tick. Compare times within each column.
The ARM starts over on a main board restart. The C52 keeps its clock.
**Last boot** retains the stopped board's rows and request times even
if the controller released reset before the next display poll. The C52
keeps request times for only the latest stop. If two or more stops occur
before the host saves the board, **Last boot** keeps the frame timings
and flags the missing watchdog times in both controller and startup views.

The controller compares its simulated ticks with monotonic host time
at each pacing checkpoint. The following readings exclude deliberate
pauses and use **guest seconds**, truncated to whole milliseconds.

- **C52 lag** is the lateness of the current batch before any adjustment.
  An early batch reports zero and waits until its deadline.
- **Peak lag** is the largest single reading during this main boot.
- **Board delay** adds up the time the board deferred to keep the
  processors together under load. It can grow even when the most recent
  lag is small. Multiply by the speed divisor for the extra host time.
  At half speed, 1 s of board delay adds 2 s of host time.

After a restart, **Last boot** retains the preceding peak and total.
The live readings start over. Older engines can omit some or all of
these readings.

If the delay grows by seconds, compare a fresh copy at a slower guest speed.
The [four-CPU trials](STARTUP.md#limited-host-cpu-time) illustrate why.
The [shared clock](STARTUP.md#keeping-the-processors-together) limits
how far the main processors run ahead of the C52. A delay by itself
cannot identify a watchdog expiry. An overloaded ARM can still miss
the next request even when the C52 reports zero lag.

**ARM private timer** counts IRQ 29 acknowledgments per core since the
main processors started. **In mask** shows how many arrived between the
first disable and re-enable of mixer IRQ 116. The counts wrap at 2³¹ and
exclude the timer pin level. A dash means the interval is incomplete
or the processor build lacks this measurement. Counts can advance while
the mixer interrupt is disabled. They cannot establish how much work
an application completed or whether a quiet core is idle or stalled.

The display and application processors have independent clock origins.
**Active area** and **Mixer total** sample the four timing words at
`0xf9080034` through `0xf9080040` in the host register mirror. Two reads
must agree and the totals must exceed the active dimensions. **Panel
total** reads a separate pair at `0x19a00808` on the display processor.
The firmware adds one to both 16-bit fields, horizontal first. The
viewer omits zero fields and checks the totals twice. **PLL base**
shows the stable [software PLL setting](STARTUP.md#video-timestamps) when
recognized. It can change before either raster. **Processor A** and
**Panel clock** show the [scheduled rates](STARTUP.md#display-processor-and-panel-clocks)
at the last serviced panel boundary. These are model settings, rounded
to 0.001 Hz. Both stay near 59.998 Hz on HDMI 5 and without an input. A
panel clock marked **provisional** is the shared 60 Hz that runs until the
guest has set up processor A, or an older engine. **Picture mixer** and
**Menu layer** give the current rates of the
[two mixer interrupts](STARTUP.md#mixer-interrupt-rates).
The picture mixer follows the panel. The menu layer has a raster of its
own and shows no rate while that raster is off. **Mixer edges** and
**Mixer skipped** count frames of the picture mixer. Capture and
display use the same [400 MHz timestamp scale](STARTUP.md#video-timestamps).
The mask, flip and unmask times all use the ARM clock. **Display timing**
shows the first flip in whole milliseconds. **Startup timing** samples
the distributor at the flip, including within the unmask millisecond.
A negative **From unmask** places the flip before re-enable.
**Unmask to ack** uses nanosecond samples from the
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
**Watchdog req.** counts 25-second application watchdog requests delivered
to the C52. A limit really ends [one to two seconds
early](STARTUP.md#controller-clock). **Other intervals** records the count, first and latest
interval and delivery time for other durations on that same command.
For example, **40 s to 25 s** measures elapsed C52 time between the last
40-second request and the first 25-second request in that boot. If the
controller stopped the board before any 25-second request, the last
interval can instead be compared with the stop. These gaps measure
delivery times. They cannot establish acceptance, expiry or the reason
for a reset.

**Stop signal** gives the first falling edge of supply or reset release
while the main processors were running. Both can fall in the same
controller instruction. The model waits for 200,000 consecutive samples
with both lines high before reporting a restart. It samples once per
instruction or once per peripheral cycle in [IDLE](STARTUP.md#c52-idle-and-wake).
The timestamps are in C52
seconds at [144,000,000 ticks per second](STARTUP.md#controller-clock). **Request to stop** uses only a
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
**Host read time** and **Host write time** sum QEMU's elapsed times for
the card operations. They include host scheduling and filesystem delays.
The guest clock divisor does not scale these totals. The counters exclude
the [SD bus copies](STARTUP.md#full-sector-emmc-transfers) and cannot establish
the latency of the TV's flash or the duration of a startup stage.
The M60-D1 build can serve a buffered 512-byte sector read from the
host page cache using [`RWF_NOWAIT`](../hardware/sx7a-sector.patch).
Only a complete read from an unlinked writable regular file qualifies.
A miss, short read or unsupported flag uses QEMU's normal worker path.
Writes, direct I/O and read-only USB media keep their existing backend paths.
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

On the M60-D1 each core also runs a scheduler from its own CP0 Compare
timer: input 0 on the display core and input 1 on the AV core. The
[media clocks](STARTUP.md#media-core-clocks) set how fast those timers
run. The AV core's 4 ms driver timer uses input 28.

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
**Watchdog polls** counts the guest's questions to the converter (`0x0106`).
The converter answers with its own count of them since its start, in one
byte, so a smaller number than before means that it started again.
The C52 watchdog has its own report. **Main requests** and **HDMI 5
requests** count recognized source selections. **Timing reads** and
**Signal reads** count complete HDMI 5 timing and status replies consumed
from the FIFO with a stable signal. A request alone leaves both unchanged.
The C52 panel bus counters continue through
standby and reset on a cold boot. The dimming SPI model counts transfers
without simulating the brightness of individual LEDs. It cannot program
the converter over the missing secondary SPI interface.
**Backlight** has nothing to do with that SPI port. It shows what the
guest asked of the [panel converter](#panel-backlight).

Click the TV display to send arrows and Enter as infrared buttons. Select
a port, slider or text field to use those keys there instead. The remote
and panel share the same transmitter queue.

**Hardware → Board** also keeps the most recent 64 changes in this session.
The timeline covers processor starts, power changes, graphics, card and USB activity,
light samples, amplifier mute and shutdown changes, rejected amplifier
transfers and HDMI activity. CPU session timestamps follow the
[controller clock](#reading-the-bench). A start records a processor launch, without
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

On the converter path the desktop draws the source, the overlay and then
the primary. In this mode the 488 driver turns plane 2's blending off
inside the chip and sends the plane to the panel converter on its own
link. The converter adds it to the finished main picture, which already
contains the input and plane 1. The stock media player relies on that
order. It puts a photo on plane 1 and its menu on plane 2. On the direct
path both planes share the main mixer and the overlay stays on top.

The driver scales a 1080p page on plane 0 or 1 to the active picture of
the main mixer. An overlay therefore targets 1920 × 1080 or 3840 × 2160,
depending on the input, from the same origin. The [plane checks](../tests/sx7b_flip.c)
cover both sizes and the [desktop checks](../tests/desktop_check.py) both orders.

The saved profile 488 driver's `prolx_show_plane` sets local OSD1 bit 2
at `0xf9540840` and global bit 25 at `0xf9541800` to show plane 1. It
clears them in reverse order to hide it.
The emulator reads their mirrors at `0x09540840` and `0x09541800`.
`prolx_is_plane_open` reads the same global word for both planes.
Bit 26 represents the converter primary. Its local enable is bit 2
at `0xf9500040`.

For a full-size converter overlay, **gate on** means both secondary
bits are set. When both clear, **gate off** hides the secondary page
if it was previously enabled or if a valid primary is latched with
both primary enables set. This also works when the first secondary
submission arrives with its gates closed. The viewer checks the controls
before and after capturing both pages. If they change, it holds the
previous graphics. The video source and cover can still change.
Initial zeros without evidence of either active plane
(**unknown**) and conflicting secondary bits (**mixed**) keep the layer
visible. The startup logo and direct path keep their existing behavior.
Black pixels retain their alpha.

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
uses a separate path when the group 215 module loads with `post_blend=1`.
**Post alpha** shows that path's enable at `0xf9a0015c` bit 2.

**Color key** and **Post key** report the request read by
`prolx_get_colorkey` with this module setting. The source selector
chooses the register, independently of the plane ID.

| Source selector | Modeled request in the host mirror |
| --- | --- |
| 0 | `0x09560034` bit 24 |
| 1 | `0x09560034` bit 30 |
| 2 | `0x09a0015c` bit 1 with post blending |
| 3 | `0x09560270` bit 3 |

**Local bit** is bit 0 of the plane's `+0x2c` word. The setter clears
it on enable and sets it on disable. Both the request and the local
bit can be zero at initialization. The viewer never uses these fields
to turn a color transparent. Other drivers can select different paths.

An opacity byte at `+0x64` can survive disabling the override. The report
uses it only while bit 25 at `+0x34` is set. These are driver requests
observed in the register mirror. The stock library's request to put an
OSD on top has no matching handler in the inspected driver dispatch, so
software cannot change the order above. No global blend equation has been
verified. The viewer uses pixel alpha and does not expect colors that were
multiplied by it: the soft edges that the stock software draws keep their full
color. That is evidence from the software, not a reading of the panel.

**Converter OSD requests** records the most recent plane request and
the ARM times of the last on and off requests (`0x0413`). It also shows
the source selector from recognized `0x050f` requests and counts
separate blanking requests (`0x0418`). These commands go to the panel
converter. They do not drive the two SX7 graphics enables. While the last
plane request is off, the panel shows no graphics at all, only the video.
The stock software keeps the plane on, apart from 0.1 s at startup.
Older engines can omit these counters.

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
first. HDMI 5 has none while [another input is shown](#hdmi-5-cable-events). Only the selected picture appears behind the graphics. Use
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

Under **Ports**, switch from **Test pattern** to **Moving pattern**
to check video beneath the graphics without changing the HDMI timing.
The separate Lumo TV firmware lab offers **Motion** on each generated
source. The moving target shows one black mark per socket number.
The converter follows the selected receiver's vertical sync count,
advancing once per progressive frame or pair of interlaced fields.
It can skip to the latest picture if a tick is late. The source returns
to the original bars when motion is turned off. Static charts remain
the default for the bench, demo and firmware lab. The desktop keeps
the last complete picture during a write. On a new lock it reads the
whole raster. Within a lock it updates just the rows swept by the
target, preserving the 1∶1 pan position. A board restart clears
the old picture and keeps the motion setting. Desktop redraws can skip
frames. Use the receiver counters to measure the input rate.

In the host-only `sx7pattern` memory file, the first two 32-bit words
identify a continuous lock and the routed source. The next word is an
odd/even write counter. Words 3 and 4 hold the 64-bit picture number,
low word first, with zero for the static chart. Word 5 holds the host's
per-socket motion mask. The reader checks the counter and source on both
sides of a raster copy. A retune invalidates the lock. A moving picture
keeps the same lock. Run `make check` for both receiver paths, stale
reports and incomplete copies. Rebuild the engines before using this
control in the firmware lab.

Before lock, **HDMI capture** shows the selected input, 5 V sense,
hot plug, DDC enable and EDID availability for a connected HDMI 1–4
source. The last three conditions must all hold on the same switch
channel before the test source starts its clock. HDMI 5 reports its
converter's EDID separately. A 5 V test plug never supplies a clock.

**Failed check** identifies the first reason the model rejected an EDID.
The reader checks the base header, the expected two-block layout, both
checksums and the CTA block lengths. Only the reason and accepted
capabilities leave the virtual device. A missing report, a table being
copied or an older engine may leave the reason blank.

When a DDC bank is enabled before its table is complete, the C52
model now retries that bank on the next pin sample (every 4,096
controller steps). Previously a corrected table could wait for the
full refresh every 1,048,576 steps. Valid banks retain that refresh
interval. A [controller check](../tests/sx7a_c52.cpp) changes one
checksum with DDC and hot plug high. Only that bank regains its
valid bit, without borrowing another input's modes.

In one prepared group 215 run with experimental panel timing, HDMI 1
was selected at 21.644 controller seconds. All four hot-plug pins were
high and all four DDC channels enabled. Only HDMI 2–5 had valid EDIDs.
The guest drew **No Signal - HDMI-1** and never acquired a clock across
four source changes. At 102.864 seconds the application had issued 16
watchdog requests. A repeat on the same build had four valid main
profiles at 7.942 seconds and displayed the chart at all five settings.
The first run localizes the missing input to a condition before lock.

A later trace found the cause in the stock software. The main program sends
the four profiles to the standby controller as 64 messages. A message that
finds no place in the queue for half a second is dropped, which the guest
logs as `MCU Send Failed`. One earlier command always holds the queue for
1.5 s, because the controller answers it with a type that the sender does
not expect, and the sender tries three times. If the profiles follow within
about a second, one of their messages is lost. HDMI 1 comes first, so it is
the one without a valid profile. They followed after 0.6 s in the traced bad
start and after 2.2 to 5.4 s in 38 good ones. A new start repairs it.
Whether a TV ever loses the message is not known.

A later comparison used the [combined changes](STARTUP.md#startup-with-the-combined-changes),
the same prepared HDMI 1 checkpoint and a temporary C52 write counter.
Six starts at normal speed and six at half speed produced valid EDIDs
on all four main channels. HDMI 1 had 257 writes to 256 distinct bytes
in every start. All occurred before DDC enable, over 4–5 ms on the C52
clock. At normal speed the first enable was at 11.394–13.335 s. At
half speed it was at 6.707–7.982 s on five starts and at 33.276 s on
the sixth. This short test ended after profile validation. The delay
preceded the profile writes, and the missing profile did not recur.

**Recent events** records each new timing read separately from the
picture becoming active. The guest can read both inputs, select one
and still leave a solid color over it. In that case **HDMI capture**
shows **Selected · timing read**, the current cover and **No HDMI
picture**. The other input can stay locked and available for sampling.

**Model requires a fresh clear** explains why HDMI 1–4 can still have
no picture with a clear cover. The last clear can predate the current
lock. After a loss, the [main receiver path](../hardware/lumo-video.h)
requires a new clear command while the current timing is sampled.
Compare **Cover count** in **Panel output** before and after a retune.
HDMI 5 can follow a new complete timing read with the cover left clear.
These are emulator rules. The status line does not change the picture.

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

### Green bars without Game Low Latency

The stock software of the M60-D1 has a fault. Choose picture mode Computer,
or a custom mode based on it, for an RGB or YCbCr 4:4:4 signal on HDMI 1 to
4 and switch **Game Low Latency** off. The picture moves to the left, and
green bars appear. The emulator shows the same picture, and the event list
says why. Switching Game Low Latency on ends it.

The bars are not a drawing that waits for these settings. They follow from
registers that the stock software writes, read by
[sx7a_line_start.py](../sim/sx7a_line_start.py):

1. HDMI 1 to 4 pass the line units of the display processor. Unit A at
   `0x19600000` takes a picture of up to 1,920 columns or the left half of a
   wider one, unit B at `0x19680000` the right half. HDMI 5 uses neither.
2. The picture blocks in this path delay every line by 314 columns. The
   low 13 bits of register `0x14` tell a unit in which column to start:
   320 with the blocks and 6 with Game Low Latency, which skips the wait.
3. A 4:4:4 picture bypasses the blocks. The software therefore switches Game
   Low Latency on with it. Once the user switches it off, the software
   writes 320 again, although the blocks stay bypassed. Each unit now starts
   its lines 314 columns too late.

Each unit has a frame interrupt, 30 for A and 32 for B. The display firmware
queues register writes for a unit and carries them out there.

Bit 0 of register `0x1840` tells whether the blocks are in use. The software
sets it in unit A only. In unit B it writes no more than the sizes in the
same word. The emulator therefore reads unit A's bit for both.

The software also has a lock for the setting, meant for 4:4:4 pictures. It
remembers such a picture only while the signal is HDR, so in SDR the setting
stays free. It did on the TV in every mode that was tried.

| Game Low Latency off | Line start | Picture blocks | Picture |
| --- | --- | --- | --- |
| Mode Standard | 320 | In use | Whole |
| Mode Computer, 2160p60 in 4:2:0 | 320 | In use | Whole |
| Mode Computer, 4:4:4 | 320 | Bypassed | 314 columns late |

A whole line has 2,200 columns. The late start cuts off its first 314, and
its end shows what follows the picture. The columns below count from the
first one of the picture, or of the 1,936 that a unit takes at 2160p.

| Columns | 1080p | Each half at 2160p |
| --- | --- | --- |
| After the picture | Black up to 2,142 | One held sample up to 2,144 |
| Zero samples, green | 2,142 to 2,198 | 2,144 to 2,200 |
| Next line | From 2,200, after two black columns | From 2,200 |

In the emulator the stock software also ended the state by itself and stored
On again: after another input, after a new signal, and in a mode that uses
4:4:4 after one that does not. One change of mode does the opposite. A
custom mode keeps one value for all inputs. Store Off in it where that does
no harm, on HDMI 5 or with a 4:2:0 signal. Then choose it on HDMI 1 to 4
while Computer shows a 4:4:4 signal. The bars appear although nobody
touched the setting. These changes were not tried on a TV.

The units were compared with a real M60-D1 on December 23, 2026. A computer
on HDMI 4 showed a labeled test picture, and the TV was photographed with
Game Low Latency off. Bars appeared at 1080p120 in RGB, 1080p60 in YCbCr
4:4:4 and 2160p30 in RGB, but not at 2160p60 in 4:2:0. HDMI 5 stayed
normal in every mode. After correcting the camera's view, both the edges
and the width of the bars agree with the registers within two columns.

Three details are not in a register that is understood. They come from the
photos: the picture is also about seven lines late, zero samples appear as
the green of BT.601, and unit B holds the start of a line instead of its
end. Other widths follow the same rule but were not compared. A source with
4,096 columns is cropped before the units and shown whole.

The stock software hides HDMI 1 to 4 behind black while it changes inputs,
formats or Game Low Latency. It clears bit 1 of `0x19560000`, and the line
start can hold any value until then. The desktop app follows this bit, so
the picture appears five to seven guest seconds after an input key.

### HDMI-CEC wire

The stock controller program runs CEC in software on port 0 pin 7. It
drives the wire low, releases the pin by clearing bit 7 of SFR `0xd2`
and samples it. While it listens, an interrupt reports each edge. Every
two seconds it polls the other addresses in turn to find devices. A device
answers its own address by holding the released wire low.

In CPU mode, plug something into an HDMI socket under **Hardware → Ports**
and choose a **CEC device** below it. A 5 V plug is enough. The device takes
its physical address from the EDID that the TV serves at that socket. After
hot plug it looks for a free logical address and announces itself.

Both devices report their physical address, name, vendor, CEC version (1.4)
and power state when asked, and follow Standby and the remote's power keys.

| Device | Logical address | Also handles |
| --- | --- | --- |
| Playback device, "Test Player" | 4, 8 or 11 | Stream path, active source and menu state |
| Sound bar, "Test Sound Bar" | 5 | System audio mode, volume and mute keys, audio descriptors (stereo PCM and AC-3), start and end of the audio return channel |

Any other message to one of them alone gets a Feature Abort. The names and
the vendor number are made up. **Play** and **Standby** below the selector
stand for buttons on the device. Play sends Image View On and Active Source,
and Standby sends the whole wire to standby. The TV can also select the
player, which then becomes the active source. Otherwise a device never
starts anything. **Hardware → Board → HDMI-CEC** lists the messages. It names
the keys of the remote, but not which digit was pressed.

The devices run in the controller's process, on its simulated clock.
[lumo-cec-wire.h](../hardware/lumo-cec-wire.h) handles bits, acknowledgment,
arbitration, retries and line errors.
[lumo-cec-device.h](../hardware/lumo-cec-device.h) decides what a device
says, and [lumo-cec.h](../hardware/lumo-cec.h) joins the devices with the
controller's pin and the desktop.

| Aspect | Basis |
| --- | --- |
| Pin, driver enable, edge interrupt at vector `0x4b` | The stock controller program. Bit 3 of SFR `0xe8` enables the interrupt. Bit 7 of `0xf3` selects the wire's level, and the program inverts it after each edge |
| The interrupt lasts as long as the wire has that level and shares the priority bit of Timer 1 | Assumed. The program would work the same with a latched edge |
| Bit times, retries, waiting times and messages | The CEC specification in HDMI 1.4. The devices send its nominal times and accept its limits |
| The return channel needs an audio system at 1.0.0.0 | The stock software. Connect the sound bar to HDMI 1 |
| A device at HDMI 5 has the address 5.0.0.0 and does not wait for hot plug | Assumed. The converter serves that EDID, out of the controller's reach |

A synthetic TV checks [what the devices say](../tests/sx7a_cec.cpp) and
[the rules of the wire](../tests/sx7a_cec_wire.cpp), with nominal times and
with the longest and shortest that the specification allows. The
[controller check](../tests/sx7a_c52.cpp) covers the latch, enable and wire
levels, and the [core's check](../tests/sx7_c52.cpp) the interrupt. With the
CPU engines built, [another check](../tests/test_controller.py) runs a small
synthetic program on the controller. It finds the player and asks for its
address.

The stock software works with both devices:

- With the sound bar on HDMI 1 it turns on system audio and the return
  channel within two seconds. The volume keys then go to the sound bar.
- It shows the player's name, and the remote's keys reach the player. **Play**
  switches the TV to that input.
- **Play** also wakes the TV. The main board starts after 0.45 s, and the
  input appears about 23 s later.
- It obeys the player's **Standby** only while it shows that player. The
  screen goes dark after 0.2 s and the main board turns off 21 s later. On
  Home it ignores the message.

Without a device a released wire reads high and no poll is answered.
Earlier builds returned the level the program had last driven. Every
poll looked answered, so the TV found a device at each address from 1
to 14 and kept asking all of them for their physical address. How the
other port 0 pins read while released is not known. They read as latch and
pin, like the other ports.

### Converter reset

The standby controller holds the panel converter in reset while its port 1
pin 2 is low. The stock controller program does that at its own start and
when the main processor sends it `19 92 01`, and releases it on `19 92 00`.
The [reset model](../hardware/lumo-frcx-reset.h) follows the pin. A held
converter does not answer on I²C and the player reports the screen as off.
After the release every setting from the guest is gone, the count of
`0x0106` starts again and a panel that `0x0127` switched off has power.
Only what `0x0102` saved is left. For 5.55 seconds its status byte reads 0
and commands wait in its input, which has room for 32 bytes. Then it carries
them out, and `0x0105` gives 2 for a finished start. Two starts of a TV took
5.5 and 5.6 s, within 0.1 s, and the first reply answered a command that had
waited. The model drops a command that no longer fits, which is an
assumption.

Reading the status byte clears it: on a TV the second of two reads gave 0
in all 346 cases. A reply that nobody has read does not disappear
completely. Up to 32 bytes of it are already in the converter's bus unit and
come before the next reply. Commands without data have no reply, only the
status byte.

**Panel output** shows whether the converter is held and how many
**Resets** it has had since the main board started. One is normal, because
the controller releases it once during a start.

### Panel backlight

The panel converter drives the LEDs of the M60-D1. The stock software
only sends it settings:

| Command | Setting |
| --- | --- |
| `0x011c` | Panel light on or off. Off also covers the video in black, and on removes the cover, whatever `0x0402` set before |
| `0x0127` | Switch the panel off for good: light, picture line, then panel power. Only a new start of the converter brings it back |
| `0x01f3` | Asks for the converter's own delay. A TV said 85 ms at 60 Hz, 10 ms there with low latency, and 7 ms at 120 Hz. Other rates are derived from these, with 10 ms more at 50 Hz. Low latency follows `0x1027` alone: motion smoothing made no difference on a TV |
| `0x031e` | Picture rate for the lamps, which flash 100 times a second for 25 and 50 Hz and otherwise 120 times |
| `0x0600` | Backlight level, 0 to 100 |
| `0x060d`, `0x060e` | Auto Brightness curve (0 off, 1 to 3) and the light sensor's reading |
| `0x060f` | Active LED Zones, and HDR for the values 3 and 4 |
| `0x0610`, `0x0319` | Clear Action, and the LED current with and without it |
| `0x031f` | HDR state of the source |
| `0x0612` | The panel's limits and curves, 52 words. `0x0611` reads them back |

The stock software also calculates a checksum of these settings, stores it
in the converter (`0x031b`) and has it saved (`0x0102`). At the next start it
reads the checksum back (`0x031c`) and sends the table and the LED current
only if it differs. The converter keeps those three over a cold boot. A new
session starts without them, like a converter that was never set up.

The [backlight model](../hardware/lumo-backlight.h) keeps these values
and repeats the converter's duty calculation, which was read from its
program. With Auto Brightness off, the level sets the duty on a straight
line between two limits. With it on, the sensor alone sets the duty on one
of three curves and the level has no effect. HDR ignores the sensor and
Clear Action. The limits and curves come from the guest's own table.

**Panel output** also shows **Panel power** and the rate that the guest named
for the lamps, or a dash if it named none. The readings of the last boot add
**Power was cut with the panel on** if the board lost power before the guest
sent `0x0127`. The stock software always sends it first. The half second
that the panel needs to switch off is not modeled.

The viewer dims the picture to match. **Session > Panel backlight** turns
that off. The 1:1 view, the captures for assistants and the guest never
include it. **Hardware → Board → Panel output** lists the settings, the
duty and the resulting share of the full light.

A stock guest sent its table and switched local dimming on by itself. Level
and Auto Brightness matched its Picture menu. With Auto Brightness on
**Low** the duty was 19 to 24%, depending on the sensor, and with it off 74%
at level 70 and 70% at level 66. HDR and Clear Action were not tried there.

These points are choices of the model:

- The computer's screen at its own brightness stands for the LEDs at full
  duty. An exponent of 2.2 turns the share of light into picture values
  (`GAMMA` in [backlight.py](../sim/backlight.py)). The TV's light in nits
  is not known.
- Until the guest sends its table, the limits are 15% and 100%. Until it
  sends a level, the picture is not dimmed.
- Until the guest sends a sensor reading, for example because no sensor
  was attached at startup, the level applies.
- Changes are immediate. The converter moves to a new sensor value in small
  steps.

**Local dimming.** While Active LED Zones is on, the picture itself sets
64 zones, 8 by 8. The main chip sends no brightness for them, so the viewer
[works them out](../sim/dimming.py) from the picture it draws, graphics
included, in the order that the converter's program uses:

1. Measure 24 by 16 segments.
2. Follow a brighter segment slowly and a darker one quickly. HDR follows
   at once.
3. Raise the result to a floor of about 2% with a slope of 1.5, smooth it
   over the neighbours and average it into the zones.
4. Raise the picture's values where the light is low.

Because of step 4 most of the picture looks the same. Visible are small
bright details on a dark background, which stay dimmer, and bright areas
that take about a second to reach full light. **Session > Panel backlight**
covers this too.

These parts are choices of the model:

- The rule of the measurement is in hardware and not known. The model uses
  the brightest color value among small averaged cells.
- The numbers are round ones near the converter's, not its tables. Its
  gain for dark zones is a little weaker. How often it repeats the steps is
  not known, so the times are estimates.
- The light of a zone fades into the next over about a third of its
  width. The real spread also has a weak, wide tail.

Missing are the treatment of black bars, the extra LED current for HDR
peaks and the glow of black, since the panel's contrast is not known.

### Picture settings

The converter also applies most of the Picture menu to the video. The
[picture model](../hardware/lumo-picture.h) turns the guest's commands into
register values with the curves that were read from the converter's own
database, and the [viewer](../sim/picture_color.py) recolors the source:

| Command | Setting |
| --- | --- |
| `0x100a`, `0x100c`, `0x100e`, `0x1010` | Contrast, Brightness, Color and Tint, 0 to 100 |
| `0x1007`, `0x102a` | White balance: gain and offset of red, green and blue, all or one of them. A color that is switched off has gain 0 |
| `0x1026` | Color Tuner, one value or a list |
| `0x1029` | Gamma and the 11-point white balance |

**Session > Picture settings** turns them off in the window. Captures for
assistants leave them out unless `emulator_capture` gets `colors`. **Panel
output** lists the values. In a stock guest, Standard mode with Color 63
showed stronger colors, and red switched off in the Color Tuner took red out
of the picture while the menu kept its colors.

How strongly the converter's hardware acts on these values was not measured,
so the colors are an approximation:

- The settings change the video and not menus or other graphics.
- An offset counts in 1/4095 of the full output. The end of the Tint scale
  turns the colors by 45°, up toward green.
- The largest hue of the Color Tuner moves a color half the way to the next
  of the six.
- Gamma 2.2 leaves the picture alone. Between the 11 points the change is
  linear, while the converter uses a smooth curve.
- Sharpness, noise reduction and the readback of these settings are not
  modeled.

**Wrong color format.** `0x0503` names the color format of the source on the
screen and overrules what HDMI 5 found itself, until the guest chooses a
source again or its signal returns. The stock software sends it for the main
processor's picture, and with RGB for HDMI 5 at a cold start there. On a TV,
4:2:0 from a PC at HDMI 5 turned purple after a program named RGB: dark gray
became about (165, 0, 185) and white stayed white. The viewer and every
capture repeat that for YCbCr used as RGB, with a strength taken from one
photo. White loses some green here.

The main chip sends RGB, or 4:4:4 in Computer mode with an RGB or 4:4:4
source. The model reads that from register `0x195603c4`, whose meaning is
inferred: in a stock guest the software named the matching format after every
change, and kept the picture covered until then. If a program names RGB for
4:4:4 there, the viewer shows the same purple. No TV was seen with that pair.
Other wrong pairs were not seen either and appear only as **Color format** in Panel output, for example "YCbCr
4:2:0 · used as YCbCr 4:2:2".

### HDMI 5 cable events

The panel converter reports changes through a wire of its own. It pulses
input pin 0 of the SX7, which raises ARM interrupt 64. The guest selects the
events with converter command `0x0125` and then fetches them with `0x0126`.
The [converter model](../hardware/lumo-frcx.h) announces changes of the 5 V
supply and of the signal on HDMI 5 through the [input
pins](../hardware/lumo-gpio.h). The stock library also knows events for
latency, a blue screen and the panel link. The model sends none of them.

Its receiver runs while `0x050e` shows HDMI 5. For another input,
`0x051d` wakes it for five seconds and takes hot plug away for 0.8 s, so that
the device there reads a new EDID. Afterwards the receiver is off, whatever is
on the screen then. This was read from the converter's program. That a hidden
HDMI 5 reports no signal changes is an assumption.

Without this wire the stock guest saw a new cable only when it next looked by
itself, up to 15 s later. With it, a stock guest at half speed fetched the
event about 30 ms after the cable was connected, and read the input's timing
after about 0.55 s.

## Stereo test

On the bench or while the CPU demo shows the diamond, open **Hardware →
Ports**. Connect **Test pattern** on any HDMI port, choose **Audio** and
press **Select HDMI**. After the picture appears, **Play stereo test**
plays 400 Hz on the left, 600 Hz on the right, then both. Each step
lasts one host second, regardless of the guest clock divisor. **Stop
stereo test**, mute, pause, standby or changing the source stops playback.
Unmuting or resuming leaves playback off.

The test needs a routed picture, a valid audio reading and an active
amplifier. Its tones come from the bench driver or the original AV test
program, not from the HDMI input. A local card uses **Session > TV
sound** instead and gets the same two tones over [HDMI](#hdmi-sound).
The test does not cover the stock audio decoder, DSP or speakers.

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
interrupt. The **Info** key gives the menu layer a [raster of its own](STARTUP.md#mixer-interrupt-rates),
and **Exit** puts it back on the picture's frames. The test program reads the status of IRQ 116 at the ARM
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
source even for a fully hidden draw. Copies, blends and the scaler
accept an interior crop of a padded image. The scaler clamps its filter
taps at the crop edges.
Overlap checks use the sampled rows
of copies, glyphs and scaled images. Disjoint row padding is safe to share.
True overlaps, unsupported formats and out-of-range images still fail.

The stock photo viewer decodes into the AV processor's frame memory and
scales from there to a graphics page, so the engine also accepts surfaces
in that range. The command word decides whether the scaler and the clamp
window apply. The driver leaves old values in their registers before a
plain copy. Scaled copies use the model's bilinear filter instead of the
four-tap coefficients that the driver uploads. Fine detail in a photo can
therefore differ from the TV.

### Locks and wake-ups between processors

The ARM, display and AV processors share 28 hardware locks for their
messages, in two banks of 14 words at `0x15024068` and `0x1001404c`.
Reading a free lock returns a one and claims it in the same step. Writing
a one releases it. The addresses come from a table that the stock message
driver and both MIPS programs carry. [lumo-locks.h](../hardware/lumo-locks.h)
models them.

Each ARM core runs on a host thread of its own, which the host can stop at
any time. On the TV all four cores run at the same pace, and some stock
code relies on that. To wake a task on another core, the kernel interrupts
that core and only then releases its last lock. On the TV the lock is free
long before the task runs. In the Fusion module that task soon frees the
memory with the lock in it. In the emulator the first core could fall so
far behind that its release hit the next lock at the same address. A core
later waited for that one forever with its interrupts masked. The heartbeat
to the standby controller stopped, and the controller reset the board 25
seconds later.

So a core that interrupts another one while its own interrupts are masked
now gets to unmask them before the other core enters its interrupt
handler. [lumo-wakeup.h](../hardware/lumo-wakeup.h) waits for it, up to
50 ms of host time.

The generated HDMI guest measures both rules. It counts how often a woken
core overtakes the release in 2,048 wake-ups, and it reads every free lock
twice. The [wake-up](../tests/sx7a_wakeup.c) and [lock](../tests/sx7a_locks.c)
tests cover the details without a guest.

### ARM engine

QEMU translates the guest's ARM code for the host and keeps the TLB in
software. With the stock software most of the host's time went into the work
around the translated code. Five patches reduce that work. They are meant to
change nothing for the guest but the speed.

| Patch | Host work that it saves |
| --- | --- |
| [sx7-speed](../hardware/sx7-speed.patch) | Performance counters that are stopped, and TLB tables without entries |
| [sx7-tlbi](../hardware/sx7-tlbi.patch) | Stopping all cores once for each page of a range that the kernel invalidates |
| [sx7-locks](../hardware/sx7-locks.patch) | Waiting for QEMU's one big lock at system calls, aborts, returns from exceptions, `SEV` and the clock register |
| [sx7-asid](../hardware/sx7-asid.patch) | Emptying the TLB at every change of the address space, and stopping the other cores for a page that none of them holds |
| [sx7-lookup](../hardware/sx7-lookup.patch) | Finding the next block after an indirect jump, which browsers do all the time |

[A stress program](../demo/sx7_stress.c) for four bare cores remaps, rewrites
and runs pages at random and compares the results with what they should be.
Run it with `make check-stress`. It found three faults that QEMU 11.1.4 has
without these patches as well. In each of them a core went on with code that
had been replaced:

- After an invalidation in a 1 MiB mapping, QEMU forgot the cached jumps to
  one 4 KiB page of it, and not those to the rest.
- In two places QEMU asked whether a page holds translated code before it
  took the lock of the TLB. If another core translated the first code of that
  page at this moment, later writes to it went unnoticed.

`sx7-asid` repairs all three. One limit of QEMU remains: if a core rewrites
an instruction while another core runs it, the old one can stay in use. For
most instructions the architecture allows any result in that case.

### Standby controller

The controller is an 8052 that runs the stock program all the time.
[lumo-c52.h](../hardware/lumo-c52.h) has its instructions, memory, timers,
serial transmitter and interrupts. [lumo-8052.h](../hardware/lumo-8052.h)
adds the rest of the chip and the board, and
[controller.cpp](../native/controller.cpp) runs both as a program that also
sets the pace for the other processors. It needs about a seventh of a host
processor at normal speed. Instructions take the machine cycles of Intel's
data sheets. How long they take on the real chip is not known.

Earlier versions used the uCsim simulator, which needed more than a whole
processor. The core was compared with it after every instruction, over
372,000 random programs with 1.26 billion instructions and over 285 s of
recorded traffic between the stock program and the board. Both agree except
where uCsim departs from the data sheets:

- Bit instructions on RS0 and RS1 did not switch the register bank.
- The program counter did not wrap at 64 KiB, and `MOVC` read beyond it.
- Timer 1 also counted into the baud rate while Timer 2 supplied it.
- The parity flag, `MOV A,ACC`, the order of waiting interrupts, interrupts
  by level and the instruction after `RETI` or a write to IE or IP, during
  which none is accepted, did not follow the rules.

### Antialiased solid fills

The software GPU can reuse edge coverage across an axis-aligned rectangle
when each edge distance varies along just one axis. It checks both
triangles, the pixel centers inside the scissor and the precision of the
coverage calculation. A possible change in the rounded weight sends the
draw through the triangle renderer. Each row still blends against its
own destination pixels. The raster checks compare both paths with both
diagonals, fractional edges, clipping and color masks.

### Branches and abandoned draws in the SmartCast interface

After the online SmartCast update to 5.20.0-2319.16408, the setup
screens draw with the Mali GPU instead of only the 2D engine. These model
limits rejected such jobs and left the screen black. They are fixed.

- **Pixel program branches.** One unpremultiply program skips its
  divide with a forward conditional branch when alpha is zero. The
  [pixel decoder](../hardware/lumo-fragment.h) now evaluates both paths.
  At the branch target, every register the skipped bundles changed
  becomes a per-pixel select on the branch condition. The branch reads
  the values its own bundle wrote, as Mesa's Lima scheduler assumes.
  Values follow IEEE arithmetic, so a skipped `1/0` becomes infinity
  rather than failing the pixel. Programs this fast path declines go to
  the [general interpreter](#general-pixel-programs-and-primitives).
- **Abandoned draw state.** The stock driver can write the state of a
  draw and then leave the draw out, for example a screen reload that a
  later clear makes pointless. The
  [command parser](../hardware/lumo-commands.h) uses the last value of
  each word before a draw and ignores what no draw uses. An unknown setup
  value fails only if a draw uses it.

The [raster checks](../tests/sx7a_raster.c) cover these fixes with
synthetic programs and command lists. No stock shader or command data is
included.

### Tile write-back

A finished tile leaves the GPU through up to three write-back units.
[lumo-writeback.h](../hardware/lumo-writeback.h) handles the settings that
the stock driver uses, and the [write-back
checks](../tests/sx7a_writeback.c) cover each of them:

- **Color and depth.** The driver numbers its outputs without gaps. A
  target without a color image has its depth output in the first unit.
- **Untouched tiles.** Flag bit 0 leaves a tile alone that no draw of the
  job reached. `glCopyTexSubImage2D` uses it to change part of a texture.
  An earlier version ignored the bit and overwrote the rest of the
  texture. That was one cause of YouTube's black first page.
- **Bounding box.** Flag bit 1 limits the output to the box in frame words
  10 and 11, for a linear image whose size is not a multiple of 16.
- **Averaging.** Setting `0x1100` averages 2 x 2 pixels into one. The driver
  builds the next level of a texture pyramid this way.
- **Component order.** Flag bit 2 exchanges red and blue.

A frame that is interrupted continues from saved images. The driver draws
the saved color as a texture, and the saved depth and stencil as a texture
of raw Z24/S8 words with a state that sends the words to the depth and
stencil buffer. The model copies those words unchanged. Xumo Play depends
on this. The driver's reload program also leaves the texture coordinate in
a register that nothing reads. The model refused that at first, and the app
went black after its start screen.

### General pixel programs and primitives

SmartCast Home draws masked, antialiased artwork with a program that
samples two textures. The fast path rejected it, Chromium's GPU process
crashed after the second failure and Home stayed black. Two additions
now run such programs. Field meanings follow Mesa's Lima driver.

- **Pixel interpreter.** [lumo-pixel-decode.h](../hardware/lumo-pixel-decode.h)
  checks a program and [lumo-pixel.h](../hardware/lumo-pixel.h) runs it
  on 2 x 2 quads: loops, discard, spilled
  temporaries, up to eight samplers, indirect uniforms, derivatives and
  destination reads. It is slower, so the fast path still gets the first
  look. The [pixel checks](../tests/sx7a_pixel.c) compare both paths over
  2,000 generated programs.
- **Early exits.** The first field of a flow operation tells a jump from an
  exit. The stock compiler ends a pixel early with the color it has, for
  example a transparent one, and it discards on a comparison or on a
  register component below zero. Mesa only discards unconditionally. The
  model took these forms for jumps to the same place, which never end. A
  discard can name several components and happens if any of them is below
  zero, which is inferred. Function calls are refused. The stock driver's
  compiler builds every function into its caller, and nothing in the driver
  turns that off. Test programs with nested functions came out without calls.
- **Scaled sums.** The adder can scale its result by 2, 4, 8, ⅛, ¼ or ½,
  as the multiplier can. Mesa never uses that and does not list it. The
  stock compiler folds such a factor into the sum. Apple TV's start screen
  dithers with it.
- **Moves in the store unit.** The unit that spills temporaries can also
  copy a register, or one component of it, into another register. The
  stock compiler does that when a bundle's other units are taken. Mesa
  does not list it. Angel's start page needs it. An offset register can
  pick the destination. Its bits are inferred from the store of a
  temporary.
- **Perspective and points.** [lumo-general.h](../hardware/lumo-general.h)
  rasterizes draws whose vertices have a `w` other than one, and supplies
  point coordinates. [lumo-commands.h](../hardware/lumo-commands.h) turns
  points and lines into triangles and accepts triangle strips and fans,
  line loops and strips, depth range (`0x1000010e`, `0x1000010f`), line
  and point size (`0x1000010d`, `0x10000102`) and rectangles that the
  driver makes itself (mode 15). Those reload a saved image or clear the
  scissor box. The [primitive checks](../tests/sx7a_primitives.c) cover
  them.
- **Long jobs.** A job can hold 4,096 pairs of triangles. The hardware has
  no such limit. The former 512 stopped YouTube's home page, which draws
  its text with 520 pairs in one job, and the TV later reset itself.
- **Chained lists.** The driver writes the vertex commands and the
  primitive commands of a job into two lists of 8 KiB buffers. A full
  buffer ends with a jump to the next one, which can lie anywhere and can
  begin in the middle of a draw. Both lists are read command by command
  ([lumo-vertex-job.h](../hardware/lumo-vertex-job.h)), so a jump may come
  between any two. Before, only the vertex list could jump, and only
  between draws. About 86 draws were enough to lose a whole frame, and
  Apple TV never got past its logo. The [list checks](../tests/sx7a_lists.c)
  try a jump at every place.
- **Large targets.** Passes and textures can have up to 4096 x 4096 pixels,
  the limit of the tile grid. A texture descriptor has room for eleven
  image addresses, and the driver keeps mipmaps 11 and 12 in the 2 KiB
  behind mipmap 10. The former limit of 2048 x 1152 for a pass stopped
  Pluto TV and WatchFree+ On Demand. The [size
  checks](../tests/sx7a_large.c) cover both.
- **Infinite values.** Vertices, colors, uniforms and texture coordinates
  may be infinite or not a number. The hardware does not check them, and
  neither does the model. A triangle with such a corner covers no pixel. In
  a color or a coordinate, a value that is not a number counts as zero, which
  is an assumption. iHeart's player draws its progress bar for live radio, a
  stream without a length, at places that are not numbers. The model refused
  that job, and the app stayed black from then on. A vertex program that
  reads a constant nobody supplied is still refused. The [value
  checks](../tests/sx7a_nonfinite.c) cover these rules.
- **Jobs beside the processor.** On the M60-D1 a worker thread runs the
  jobs ([lumo-gpu-jobs.h](../hardware/lumo-gpu-jobs.h)), so the ARM, the
  controller and the timers go on while a picture is drawn. A job works on a
  copy of its registers. The core's status shows it as active, and the
  interrupt comes when it is done. A reset waits for a job that is running and
  drops one that has not begun. Up to four passes can wait between
  their geometry and their pixels. If the driver never draws the oldest, a new
  one replaces it after a second. Before, the ARM stood still for up to 771 ms
  per picture. The controller waits only 52 ms of TV time for the ARM to take a
  message, and its next message overwrites the last. Key presses got lost that
  way. The [job checks](../tests/sx7a_gpu.c) play the driver's part. The SX7B
  board draws at once, as before.
- **Work limit.** One pass may cost at most 537 million units. A unit is a
  pixel of a draw's bounds, and a longer program counts several times. Xumo
  Play's guide needs 70 million units and 1.2 host seconds for one picture,
  which the first limit of 67 million refused. Programs in the interpreter
  may take 67 million steps per pass. These limits protect the host and do
  not exist in hardware.
- **Vertex ranges.** When the indices of a draw leave out eight or more
  vertices, the driver runs its vertex program in several ranges, at most
  256. An index between two ranges names memory that the job did not write.
  Its triangles cover nothing, which is an assumption, and the rest is drawn.
- **Culled meshes.** From 700 vertices on, the driver can cull parts of a
  mesh and draw the rest as several index ranges over one vertex job. No
  public source shows its commands. The model takes a draw as part of the
  mesh before it if it reads the same positions and no new vertex job writes
  them. The render state may be repeated or left out.
- **Vertex branches.** A vertex program can jump, so loops and conditions
  work, and it can have 512 instructions. One geometry job may run 16.8
  million of them, a limit of the model.
- **Cube maps and depth textures.**
  [lumo-sampling.h](../hardware/lumo-sampling.h) finds the face and filters
  within it. Depth keeps its 16 or 24 bits. Cube maps must be tiled. The
  [sampling checks](../tests/sx7a_sampling.c) cover both.
- **Depth.** A program can write its own depth, and a polygon offset moves
  the depth of a triangle. Mesa gives the fields of the offset but doubts its
  own result, so the exact size of its unit is an assumption.
- **Arctangent.** The two operations and the product between them follow the
  public [ISA notes](https://github.com/cwabbott0/mali-isa-docs). The vector
  that passes between them is not documented. The model chooses one that
  gives the right angle.
- **Multisampling.** [lumo-multisample.h](../hardware/lumo-multisample.h)
  draws a pass once for each of four samples if a draw asks for it or masks
  some of them. The write-back stores four images or their mean. For sixteen
  samples the stock driver draws a window twice as wide and high with four
  samples each, and the write-back halves it. The places
  of the samples, their mean and the rule for alpha to coverage are not
  measured. The [multisample checks](../tests/sx7a_multisample.c) cover this.

Two stock compositor programs settled what a masked varying load does.
A two-component load with only `y` enabled delivers the second component,
so the value stays in place instead of moving to the first enabled one.
The point coordinate source also returns the fragment's `w` in its last
component. Before this, the mask on the focus ring and the application
row was sampled along a diagonal: the ring became a single vertical line
and the first tiles faded out.

No stock screen has used the features from culled meshes to multisampling
yet, and none was compared with a TV. Still rejected, because no public
source gives their encoding or meaning, are function calls in pixel
programs, a plain depth image from a pass with samples, a program that writes only the stencil, and volume
textures. The board monitor counts rejections. Programs over 65,536 steps
per quad stop.

For stock measurements, see the [initial wait for IRQ 116](STARTUP.md#irq-116-during-startup),
[400 MHz video timestamps](STARTUP.md#video-timestamps) and
[programmed processor and panel clocks](STARTUP.md#display-processor-and-panel-clocks).
The display processor and panel each run at the raster that the guest
programs, and the guest trims both to the picture from HDMI 1–4 or from the
[video decoder](STARTUP.md#decoded-video-2160p-and-120-hz). An interlaced
picture gets one output frame per field. At 24 to 30 Hz the guest programs two
panel frames per picture. Without an input, and on HDMI 5, both run at
59.998 Hz like the TV. The guest cannot follow PC timings at 70 to 75 Hz and
shows them at 60.023 Hz. The rates for interlaced and those PC inputs come
from the stock display program and were not measured on a TV. The picture
mixer on the ARM side follows the panel, and the menu layer has
[a clock of its own](STARTUP.md#mixer-interrupt-rates).

### Local boot observations

For the M60-D1, check the boot state before interpreting a blank screen.

| Observation | What to check next |
| --- | --- |
| Reset after a 40 s request and before a 25 s request | Check **Startup timing → Last boot** for the first flip and the gap to reset. Compare [fresh copies at different speeds](STARTUP.md#matched-starts-with-an-empty-factory-filesystem). |
| Repeated 25 s requests but no language page | The application reached its watchdog loop. With the stock local API configuration, a fresh install waits for a service that needs the [certificate the emulator cannot produce](#local-api-certificate-not-emulated). With the external listener removed, a [fresh install reaches the language page](STARTUP.md#fresh-installation-to-the-language-wizard). |
| HDMI 1–4 has no clock | Compare EDID, hot plug and DDC on the [selected switch channel](#hdmi-checks). The guest may publish the profile several seconds after its first primary flip. |
| HDMI is routed but hidden | Check panel blanking and the video cover first. Then check the [graphics enables](#comparing-hdmi-5-layers). On an [initialized card](STARTUP.md#stock-hdmi-and-menu-comparison) a closed secondary page retained black pixels across input changes. |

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
only. The emulator had no audio stream at that time.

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

### Video decoding and scan-out

The stock video HAL (`libhalvideo`) drives decoding through remote calls
to the AV MIPS firmware. That firmware feeds one of three decoders and
shows the finished frames through two scan-out engines. Most formats go to
an Amphion Malone decoder, which has its own processor and is called the
stream decoder below. [HEVC](#hevc-decoder) and [VP9](#vp9-decoder) each
have a decoder of their own. Offsets come from the stock firmware's
accesses. Names follow the mainline Linux drivers for the Amphion and
Hantro parts.

| Part | Model | Limits |
| --- | --- | --- |
| Transport processor (TSP) start, commands and memory DMA | [lumo-tsp.h](../hardware/lumo-tsp.h) in the ARM machine | Sorts the video and audio packets of a `.ts` file into their rings. Its microcode does not run: no broadcast channels, section filters, recording or descrambling |
| Stream decoder: boot, doorbell and interrupt 19 | [lumo-avd.h](../hardware/lumo-avd.h) in the AV core | Behavior inferred from the firmware |
| Stream decoder: command and message rings, stream tables | [avd-engine.c](../hardware/avd-engine.c), a separate sandboxed process | One worker thread. Decode time and bus load are not modeled |
| Stream decoder: frame stores | [avd-stores.h](../hardware/avd-stores.h) in the decoder process | |
| HEVC decoder: run control and interrupt 33 | [lumo-vdsp.h](../hardware/lumo-vdsp.h) in the AV core | Behavior inferred from the firmware |
| HEVC decoder: task databases, queues and frame regions | [avd-vdsp.h](../hardware/avd-vdsp.h) in the decoder process | No HDR metadata, error reports or input from the hardware demultiplexer's own queues |
| VP9 decoder: start, result, identity and interrupt 30 | [lumo-g2.h](../hardware/lumo-g2.h) in the AV core | The largest picture size is inferred |
| VP9 decoder: frame registers | [avd-g2.h](../hardware/avd-g2.h) in the decoder process | Display output only, eight bits. No tiled reference frames, motion vectors, segment maps or symbol counts |
| Pixels | FFmpeg's libavcodec, through [avd-codec.h](../hardware/avd-codec.h) | MPEG-2, MPEG-4 part 2 and H.264 in the stream decoder, HEVC and VP9 in theirs. All but VP9 bare or in PES packets ([avd-pes.h](../hardware/avd-pes.h)). No captions, VC-1, AVS, RealVideo, VP6, VP8 or JPEG |
| Field timing and interrupts 18 and 26 | [lumo-mpegdisp.h](../hardware/lumo-mpegdisp.h) in the AV core | The rate follows the programmed raster. The first polarity after a start is an assumption |
| Audio rings, sample clocks and interrupts 23 and 25 | [lumo-audio.h](../hardware/lumo-audio.h) in the AV core | An output repeats its last burst length until it gets a new one. No FIFO errors |
| HDMI sound: format detection and capture streams 0 and 1 | [lumo-audio-in.h](../hardware/lumo-audio-in.h) and [lumo-coded.h](../hardware/lumo-coded.h) in the AV core | A 48 kHz test tone in 16-bit PCM, AC-3 or E-AC-3. No DTS and no analog inputs |
| Speaker sound on the computer | [lumo-sound.h](../hardware/lumo-sound.h), read by [sound.py](../sim/sound.py) | Off until **Session > TV sound** is selected. Needs Qt Multimedia. Follows the stock volume, balance and [delay line](#sound-processing). No SRS effects or speaker correction of the audio processor. A slowed board plays slower and lower |
| [Optical output](#optical-output) | [lumo-spdif.h](../hardware/lumo-spdif.h) in the AV core, read by [optical.py](../sim/optical.py) | Compressed sound is recorded, not decoded |
| [Delay lines](#sound-processing) before both outputs | [lumo-delay.h](../hardware/lumo-delay.h) in the AV core | Applied to the host's copies only. 512 ms at most at 48 kHz |
| [Tone control](#sound-processing) before the speakers | [lumo-tone.h](../hardware/lumo-tone.h) in the AV core | Applied to the host's copy only. The shape of the filters is an assumption |
| [Sound processing](#sound-processing) in the monitor | [sound_path.py](../sim/sound_path.py) | Shows settings. The parametric equalizers do not change the sound |
| Picture in the window | [avd-present.h](../hardware/avd-present.h), read by [decoder.py](../sim/decoder.py) and placed by [sx7a_window.py](../sim/sx7a_window.py) | Drawn in the guest's window under its graphics. No scaler filters or picture settings |
| [De-interlacer](#de-interlacer) | [avd-fields.h](../hardware/avd-fields.h) in the decoder process | For decoded video. Filters and thresholds are choices of the model |
| Capture events for decoded video | [lumo-feed.h](../hardware/lumo-feed.h) in the display core | Vertical timing only. The source selector values are inferred |
| Fixed and movable memory windows of the media cores | [lumo-window.h](../hardware/lumo-window.h) | The movable window's reset value is inferred |

Every elementary-stream buffer comes from the demultiplexer driver, even
for applications and USB files that do their own demultiplexing. The
driver first loads microcode into the transport processor at
`0xf5090000` and waits for its ready word. Without an answer the driver
stops its setup and refuses each buffer request (`sf_Dmx_OpenCBuf Demux
Error`), so the stock player ran with no video data. The stream buffer
descriptors are static data in the loaded image, which the driver, the
player and the AV firmware then share as plain memory.

The stream decoder has its own view of the bus. It reads those descriptors
through a window whose origin the firmware's `Fusion_MCX_GetDescAddr`
gives as `0x15080000`, and it addresses RAM linearly where the AV core
has I/O above 256 MiB. It also divides the frame memory itself: the
firmware names a region, the decoder answers with the number of frame
stores, and `Video_Core_ChkSupport` refuses the stream unless that number
is at least four more than its reference frames.

Stream data goes through a ring, and the decoder makes room by moving the
read pointer. On a jump in a video the firmware stops the decoder and lets it
empty the ring. About 0.3 ms after the decoder's answer the driver sets both
pointers back to the start. The decoder has to follow that. The model used to
go on from its own old position, so it first decoded what was left of the old
stream, up to the whole ring. Until then the ring looked full, the player
could send nothing, and the picture waited for up to 40 s. The player reads
picture and sound from the same file, so in web videos the sound stopped too.

Each decode command names the pictures that it accepts: 1 for an I picture,
4 for an I or P picture and 3 for any. The decoder passes over the others.
After a flush the firmware asks for them in that order, so a live channel
that goes on in the middle of a group starts with its next I picture. The
decoder keeps the stream's parameter sets across a flush. The fast playback
modes use the value 5, which the model takes for any picture. That is an
assumption.

A stream can change its picture size, as live channels do for their
advertisements. The decoder then shows the last frames of the old size,
sends its sequence, resolution and picture events (2, 11 and 3) and waits.
The firmware compares the sizes in whole macroblocks, attaches memory again
and expects the waiting picture without another command. Two mistakes here
stop the channel without an error message. While a decode request runs, the
firmware's driver attaches memory only after event 11. And a request that
ends before the memory is attached is not followed by another one.

The firmware still shows some old frames at that time, often in the same
memory. The decoder leaves their bytes alone until the firmware releases
them. A release names a frame by its store number and its address, because
the number can already belong to a new frame. A picture that cannot be
decoded gives its store back.

The decoder process is optional. It needs a C compiler and FFmpeg's
development files. Without them a stream open fails in
`Thal_Video_Open(0)`, as it did before this model. About 30 seconds after
a failed Home video the application heartbeat to the standby controller
stopped and the controller reset the board. HEVC is no better off: the
firmware waits for that decoder's first answer without a time limit. A VP9
file is refused, but the player then hung when it was closed.

A decoded picture reaches the screen only after a chain of steps in the
stock software. Each one depended on something the emulator had left out:

1. The AV firmware writes a record of size and format for every frame
   into RAM above 256 MiB. It selects that memory window through
   `0x100140f8`. With the register at zero the records went to the wrong
   place, and the display firmware never saw a signal.
2. The display firmware reports the picture size to Android. The browser
   then opens a transparent hole in its page and asks for a video window.
3. The scaler registers hold that window. The desktop app
   [reads them](#picture-placement) and draws the picture there.
4. The capture block raises its vertical events for each decoded field,
   as it does for HDMI. The firmware sets the limits of its panel frame
   lock from those events alone. Without them the limits stayed zero. A
   second trailer then sent the display core into a loop with a step of
   zero, and the standby controller reset the board about 20 seconds
   later.

On a slowed board the scaler registers can follow the picture by a few
guest seconds, so a trailer can appear full size before it moves into its
window.

The [decoder tests](../tests/test_decoder.py) play the firmware's part
with synthetic streams, bare and in PES packets. Pictures that are coded as
two fields have [tests of their own](../tests/test_fields.py). The
[HEVC](../tests/test_hevc.py) and [VP9](../tests/test_vp9.py) tests do the
same for the other two decoders and compare every sample of every frame.
The
[transport processor checks](../tests/sx7a_tsp.c) follow the driver's
start, stop and restart order and send synthetic packets through both DMA
ports. The generated HDMI guest sends one more through the whole board, up
to interrupt 74. The [scan-out checks](../tests/sx7a_mpegdisp.c)
cover rates from 23.976 to 60 Hz. The [audio checks](../tests/sx7a_audio.c)
cover 8 to 192 kHz, repeated bursts, the error word and the read pointer
the firmware uses as its audio clock. The
[optical checks](../tests/sx7a_spdif.c) send made-up PCM and bursts to the
socket through both transmitters.

#### Picture placement

[sx7a_window.py](../sim/sx7a_window.py) turns the scaler's registers into
a part of the source and a place on the panel, for HDMI 1 to 4 and for
decoded video. Offsets are on the media bus:

| Registers | Meaning |
| --- | --- |
| `0x09560250`, `0x095603a4`, `0x095603ac` | Place on the panel |
| `0x0930305c` | Columns and lines that the scaler takes |
| `0x09600014`, `0x09600018` | First and last column of a source up to 1,920 wide. HDMI counts from 58, decoded video from 56 |
| `0x09560260` | First column of a wider source, plus 20. It takes two paths, and each reads 16 columns beyond the middle |
| `0x09601490` | Last line, plus 2 for progressive and 6 for interlaced HDMI up to 1080 lines. The lower half holds the width of the source |
| `0x09303030`, `0x09303064` | Source samples per panel pixel as 16.16, or the inverse in a picture smaller than its source |
| `0x09303028` to `0x09303054` | Three zones of a line with a step, slope and curvature each, for the **Panoramic** picture size |

The scaler takes about two more samples for its filter on a side that is cut.
They do not reach the panel, so the steps decide what is visible. 120
requests in ten HDMI formats came back within 1.7 source samples. A source
with 4,096 columns is reduced to 3,840 before the scaler.

Until the first request for a picture size the registers keep their reset
values. What a TV shows then is not known, so the panel stays black, the
status line says so and **Board → Panel output** has **Main scaler: Not set up**.
All of this comes from the genuine display firmware in the emulator. No TV was
compared. HDMI 5 does not pass this scaler, so its picture keeps the shape of
its signal.

#### De-interlacer

A frame of interlaced video holds two fields on alternate lines, taken at
different moments. The TV's display processor turns each field into a full
picture, with motion detection and film detection in hardware. The model
does the same in the decoder process ([avd-fields.h](../hardware/avd-fields.h)).

At each field the stock firmware sets four addresses, the present field and
the three before it. A 1080i stream in the stock USB player showed that they
are fields: the bottom one has the address of the frame's second line. The
polarity bit in the scan-out engine was set at the same time. The model
compares these four fields:

- **Still parts** keep the lines of both fields, at full sharpness.
- **Moving parts** keep the lines of the present field and rebuild those
  between them from the lines above and below.
- **Film** has frames whose two fields fit together. After a few of them such
  frames are shown whole. In a 3:2 cadence that takes about 20 frames. The
  mixed frames of that cadence are treated as video.

The TV's own filters and thresholds are not known. The model does not follow
slanted edges, so these look rougher in motion than they may on a TV.
Interlaced test sources on HDMI are not affected. They change their picture
only once per pair of fields.

#### HEVC decoder

HEVC has a signal processor of its own, which the firmware's log calls
VDsp. The AV firmware loads its program into RAM, leaves pointers in the
processor's memory at `0x11034000` and starts it with bit 0 of
`0x11008018`. All other traffic goes through shared memory. A database for
each of two tasks holds the queues for the bitstream, for time stamps, for
marks in the stream and for finished pictures. An interface block holds a
command word and the frame memory. The processor answers in a message ring
and raises interrupt 33. Commands have no doorbell, so the model looks for
them while the processor runs. The chip's own program is never executed.

Stock playback of synthetic files showed how the hardware must behave
where the firmware's code leaves it open:

- **Frames are plain rows.** The firmware crops 128 columns by adding 128
  bytes to a plane's address, or 160 for ten-bit video, so four ten-bit
  samples take five bytes. That the first of them has the lowest bits is an
  assumption.
- **The pitch is not given.** The low half of a region's stride word is the
  unit that the pitch is rounded up to, usually 128 bytes.
- **Time stamps stay in 45 kHz.** A picture descriptor repeats the value
  from the queue. The firmware halves it for the display, whose time stamps
  count at 22.5 kHz. For a stream without a frame rate it also estimates
  the rate from the halved values. With 90 kHz in the descriptor every HEVC
  file played at half speed while its sound kept time.
- **The queues lie in the second bank of RAM,** at `0x80000000`. The media
  cores reach it and the rest of RAM above 256 MiB through fixed windows.
  Until the model had those, opening an HEVC file stopped the AV core with
  an unmapped address, and the standby controller reset the board.
- **The decoder reads PES headers.** The transport processor passes on
  whole packets. For a `.ts` file the firmware sets up the decoder exactly
  as for a bare stream and queues no time stamps. A packet's start code
  cannot occur in an HEVC stream, so the decoder can tell the two apart.
  Without the time stamps from the headers the picture ran, but the stock
  player gave up after 20 seconds because the time had not moved.

#### VP9 decoder

VP9 goes to a Hantro G2 at `0x11010000`, which has no processor. The AV
firmware parses the frame headers, sets up the registers for each frame
and starts the block, which answers through its state register and
interrupt 30. Register numbers and fields match the mainline Linux
`hantro` driver for older versions of the part.

The registers name the compressed tiles but not the headers in front of
them, and libavcodec needs both. The firmware keeps a frame in one piece
while the block works on it. The model therefore searches the memory
before the tiles for headers that end exactly there, and prefers those
that agree with the size, filter and quantizer in the registers
([avd-vp9.h](../hardware/avd-vp9.h)). The real block never reads them. It
writes hidden frames to display memory like any others, because the
firmware shows them later without its help.

The identity words describe a G2 with VP9 and a largest picture of
3840 × 2160. The size is that of the firmware's own frame memory, not a
measured property of the chip.

### Signal formats

A test source sends plain HDMI, HDR10, HLG or DVI. Choose the format under
**Ports**, or with `format` in `emulator_connect`. The
[model](../hardware/lumo-format.h) changes what the source says about its
picture, not the picture: the chart keeps its SDR levels.

| Format | What the TV receives |
| --- | --- |
| HDMI | 8-bit color with an AVI InfoFrame |
| HDR10 | 10-bit color, BT.2020 in the AVI InfoFrame, and an HDR InfoFrame with the PQ curve. HDMI 1 to 4 |
| HLG | The same with the HLG curve in the HDR InfoFrame. HDMI 1 to 4 |
| DVI | No InfoFrame and no sound |

10-bit color needs a link that is a quarter faster, except in 4:2:2. That is
too fast for 2160p60 in RGB or 4:4:4, so those are not offered with HDR10 or HLG.
If the link clock stays the same, only the InfoFrames change and the signal
goes on, as when a player starts an HDR film. That is so between HDR10 and
HLG, and in 4:2:2 also from and to plain HDMI. Every other change interrupts
the signal. How a TV takes a change without a break was not measured.
**Board → HDMI capture** shows whether the display firmware has read the HDR
InfoFrame. The stock software then reports HDR to the panel converter, which
**Panel output** lists under **Backlight**. HDMI 5 has no HDR source because
the converter's program has no code for that InfoFrame.

The converter answers `0x0506` for the source that `0x050e` chose. With the
main chip shown it describes the picture on the lines between the two chips,
also with nothing plugged into HDMI 5: number `0x9f` for 1080p, `0x61` for
2160p, with the rate of the [panel raster](../hardware/lumo-panel-raster.h)
that the guest programs. This follows the converter's program. One reading on
a TV fits it. Before any choice the model reports no signal. A change shows
at once, because the converter's own measuring time is not known, and the
number of lanes is not checked. In one trial on a TV the first question,
2.9 s after `0x053a`, already had the full answer for HDMI 1. HDMI 5 with a
PC at 2160p60 had it 3.4 and 4.9 s after `0x050e` chose it, with about a
second of "still measuring" before. The model does not follow these times. Bytes 1, 2 and 9 to 12 stay 0, while a TV had
other values in some of them.

HDMI 5 also takes PC sizes. The converter reports them with their size but
with the format number 0. The stock library looks up only the number, so the
stock software shows **No Signal** for them.

### HDCP requests

A test source at HDMI 1 to 4 can ask for copy protection, as players, sticks
and consoles do. It sends no picture until the TV has answered, so the panel
stays black for a system that forgets this part of the receiver's setup.
Choose it under **Ports**, or with `hdcp` in `emulator_connect`. **Board → HDMI
capture** says whether the TV answered.

| Version | Who answers on the TV | The source is content when |
| --- | --- | --- |
| 1.4 | The receiver hardware | The display firmware has loaded the receiver's keys and enabled them |
| 2.2 | A service in the display firmware | That service has read the source's whole first message |

The [model](../hardware/lumo-hdcp.h) has no key and no cipher, and nothing is
encrypted. The stock display firmware answers both. Version 2.2 goes no
further than its first message, because the rest needs a key from the TV's
fuses. A pass therefore does not show that a real player would show its
picture. HDMI 5 has its own receiver program, which does not run here, so its
sources never ask.

### HDMI sound

HDMI sound passes through a separate audio processor before the AV core
sees any of it. The display core's receiver status looked complete without
that part, yet every HDMI input stayed silent in the stock software.

1. The audio processor finds out what the source sends. The AV firmware
   polls the answer in register `0x800a`, which it reaches through the
   ports at `0x11004000`. On a TV it was `0x80` with PCM, `0x40` for a
   device without sound and `0xa1` with AC-3: bit 5 marks a compressed
   burst, whose type is in bits 4:0. The output block has its own word at
   `0x11002010`: `0x02000200`, `0x01000100` and `0x02210221`. With
   compressed sound it names the type at once, and bit 5 and the byte
   follow with the second burst, after 31 to 37 ms for AC-3. The byte belongs to the
   second of two S/PDIF receivers. Register `0x0008` turns that one on (bit 15) and chooses its
   line in bits 14:12: 7 for HDMI 1 to 4 and 0 for the converter behind
   HDMI 5. On another line it hears nothing, compressed sound included. Lumo
   TV was silent on the TV with the wrong line. The first receiver, register
   `0x0004` with its status at `0x8006`, works the same way.
2. Until it sees a lock, the firmware opens the input for compressed sound
   and waits in its AC-3 decoder. When the byte says PCM it tells the ARM
   side, which closes that path and opens a PCM one.
3. Register `0x0130` of the audio processor selects what goes on to the
   AV core, with one byte per channel. The firmware writes `0x1617` for
   the receiver of HDMI 1 to 4 and `0x3839` for HDMI 5, whose converter
   delivers S/PDIF. It leaves the register empty for the component input.
   The samples arrive through capture stream 0 of the audio bridge.
   Compressed sound comes through stream 1, described below.
4. The firmware's PCM decoder takes 48 kHz for granted, whatever the
   source reports. The audio processor must therefore resample. That is an
   inference.

[lumo-audio-in.h](../hardware/lumo-audio-in.h) models these steps for the
charts' own sound, 400 Hz on the left and 600 Hz on the right at −18 dBFS.
Choose a format under **Hardware → Ports → Audio** to turn it on. The tone
stays at 48 kHz with 16 bits while the receiver reports the chosen format.

**AC-3** and **E-AC-3** send the same tone compressed, at 96 kbit/s in the
bursts of IEC 61937. [lumo-coded.h](../hardware/lumo-coded.h) models their
way through the TV:

- The status byte becomes `0xa1` for AC-3 and `0xb5` for E-AC-3.
- The AV core's second S/PDIF input finds the preamble, latches the burst's
  type and length at `0x11002050` and interrupts. The firmware then expects
  the next burst one period later.
- Capture stream 1 writes the frames to a ring in memory, 16-bit words
  without gaps. The firmware searches the ring for frames and decodes them.
- E-AC-3 arrives at four times the sample rate, so the receiver reports
  192 kHz. Its detector code for that rate is an assumption.

The stock software played both on the speakers as clean 400 and 600 Hz
tones, from HDMI 1 and from HDMI 5. For the first seconds after a change of
format the sound can break up. DTS is missing because the TV's EDID does not
offer it.

The same audio processor holds the TV's volume. The remote changes its
register `0x0050` in steps of a quarter decibel and leaves the TAS5707
alone, which only handles **Mute**. **Session > TV sound** applies both.
Its other stages have a [section of their own](#sound-processing).

### Sound processing

The stock software can shape the sound in two places. Which one it uses
depends on the settings file for the speaker type.

**In the firmware.** With a DTS settings file loaded, the AV core runs DTS
Studio Sound II on its PCM. A stock guest did not: its flag for a loaded
file was off, and no setting changed the samples that leave the AV core.
If a card uses it, its effects are already in the samples.

**In the audio processor.** This is what the stock guest used. Each stage
has a register that names its source. The settings files for speaker type
`0xA1`, which the stock card uses, connect them like this:

| Output | Stages after the AV core |
| --- | --- |
| Speakers | With surround: SRS TruVolume, SRS TheaterSound HD4, a mixer and voice. Then always: tone control, two parametric equalizers, a trim per channel, delay line 0 |
| Optical PCM | The same surround stages if selected, a volume per channel, delay line 1 |

**Board → Sound processing** follows the routes that the guest really set.

| Stage | In the emulator |
| --- | --- |
| Volume, trims and balance | Applied, in quarter decibels |
| Delay lines | [Applied](../hardware/lumo-delay.h). A change starts with silence, because the firmware restarts the line. The firmware counts 48.768 samples per millisecond and never sets fewer than 100. In a stock guest **Lip Sync** 0 to 5 gave the speakers 94 to 394 ms and the optical PCM 14 to 314 ms, 60 ms per step |
| Tone control: the **Equalizer** page, or bass and treble | [Applied](../hardware/lumo-tone.h) to the speaker sound. The page names its bands 100 Hz, 300 Hz, 1, 3 and 10 kHz, and one of its steps is four units of the register |
| Parametric equalizers | Shown only. They correct the TV's own speakers, for example with +12 dB at 120 Hz, and would be wrong for other speakers. **Surround Sound** and **Volume Leveling** change them |
| SRS TruVolume and TheaterSound HD4: **Volume Leveling** and **Surround Sound** | [Approximated](../hardware/lumo-srs.h) on the speaker sound. Their switches, levels and place in the route are the stock software's. The programs are scrambled, so the effects are the emulator's own and will sound different from a TV |

These points are assumptions: a line that is stopped passes its sound on
at once, a unit of the tone control is an eighth of a decibel, and the
shape of its filters.

In a stock guest with the HDMI test tone, **Surround Sound** raised the
separate left and right tones by 2.6 dB and let some of each into the other
channel. The home screen's own sound goes past both effects.

### Optical output

The audio processor connects one of several transmitters to the optical
socket. The stock software uses two of them for the TV's own sound:

| | PCM | Bitstream |
| --- | --- | --- |
| Transmitter, bits 11:8 of register `0x0003` | 3, the audio processor's own | 6, the AV core's S/PDIF output at `0x11002030` |
| Source | The AV core output that its route leads to, with a volume of its own in `0x0059` and `0x005a`. The stock software takes output 1, as for the speakers | Stream 3 of the audio bridge |
| Channel status | `0x800c` and `0x800d` | `0x11002078`, with status bit 0 on top |

The AV firmware and the TV's platform library show how they are used:

- **Digital Audio Out** picks the path. `PCM` always means PCM. The other
  choices send AC-3, E-AC-3 and DTS as a bitstream and the rest as PCM.
  With the TV's speakers off, the software also turns on a transcoder, so
  that three more codec types can leave as a bitstream.
- The AV firmware packs the bitstream itself, one 16-bit word in the low
  half of every four bytes. It does so whenever its decoder passes on
  compressed frames, even while the socket sends PCM. A DTS frame that
  fills its whole period goes out without a preamble.
- The PCM volume counts in quarter decibels. The platform's default is the
  maximum. Mute lowers it as far as it goes and also writes 1 to
  `0xf500ee14`.
- Sound from the tuner is marked as a US broadcast. Sound from HDMI keeps
  the category that it came with.

The rest comes from standards. IEC 61937 defines the preamble `F872 4E1F`,
the type and length words after it, and the distance between bursts: 1,536
frames for AC-3, 512 or 1,024 for DTS, and 6,144 for E-AC-3, which runs at
four times the sample rate. IEC 60958-3 defines the channel status.

**HDMI return channel.** The sound bar at HDMI 1 gets the same signal over
the HDMI cable once the stock software opens the channel, with bit 0 of
`0x19c000a7`. The switch comes from the display firmware, which picks it by
the chip number at `0x1500e000`. That the channel carries the optical signal
is inferred. The Ports page and **Board → Optical output** show whether it
is open.

To see it, attach the **Optical receiver** under **Hardware → Ports →
Optical out**. The page names the format and the frame rate on the wire,
with the level of PCM or the bit rate of a bitstream. **Board → Optical
output** has the details. **Record…** writes a WAV file with PCM at the
volume of the optical path, or with the bursts unchanged. It plays at normal
speed even if the board was slowed. FFmpeg finds AC-3 and DTS in such a
file. E-AC-3 needs a hint:

```sh
ffmpeg -f spdif -i optical-out.wav decoded.wav
```

The stock software was tried with files from a USB drive and **Digital Audio
Out** on **Auto**:

| Sound of the file | What leaves the socket |
| --- | --- |
| AAC, stereo | PCM at 48 kHz, transmitter 3 |
| MP3, 44.1 kHz | PCM at 44.1 kHz, transmitter 3 |
| Dolby Digital, 5.1 | The same Dolby Digital stream, 448 kbit/s, transmitter 6 |
| Dolby Digital Plus, 5.1 or stereo | Dolby Digital at 48 kHz and 640 kbit/s, made by the firmware |

With the setting on **PCM**, the Dolby Digital file leaves as PCM through
transmitter 3. The channel status names the general category and forbids
copies. When the file changes, the software
mutes the socket for four to five seconds. The **Mute** key only mutes the
amplifier for the speakers, and the socket goes on.

These points are still assumptions:

| Assumption | What would settle it |
| --- | --- |
| The mute register darkens the socket. The software sets it when files change | A real receiver on a TV |
| Bit 7 of `0x800c` turns off the PCM transmitter alone | It matters only if **Control** loses bit 7 while a bitstream is sent |
| PCM leaves at the rate of the AV core's output. The audio processor may resample it to a fixed rate | A real receiver on a TV that plays a 44.1 kHz file |

The stock software sets bits 4 and 3 of `0x800c` for a bitstream only.
What they do is not known. PCM passes a [delay line](#sound-processing)
for lip sync. The firmware delays a bitstream itself, by whole frames. A
second decoder that some programs mix into the PCM is not modeled.

With AC-3 on an HDMI input and the setting on **Auto**, the firmware sends
the same AC-3 through transmitter 6. With E-AC-3 it decodes the sound for the
speakers but leaves its bitstream output off, on **Auto**, **Dolby D** and
**Bitstream** alike, so the socket is dark. **PCM** works. On a real TV
a sound bar played AC-3 and was silent with E-AC-3. That agrees, but the bar may also have received a stream that it cannot decode. Transmitters 4, 7 and 11 would pass on HDMI's
compressed sound unchanged. They are modeled, but the stock software did not
select them in any of these cases.

### Device identities

Some stock services need per-device credentials that a public
installation does not contain and the emulator cannot create. HomeKit
cannot open its accessory certificate at `/protected/mfi/mficert.bin.enc`,
and its service restarts every few seconds. Google Cast cloud
registration receives HTTP 403. Neither prevents the rest of the
interface from running.

### Second SD host

The M60-D1 has a second SD host at `0xfb00c000` on interrupt 59. The stock
kernel probes it at every start. A TV's kernel counted 52 interrupts during
that probe and none later. They fit a host that reports a card on which no
command gets an answer: Linux then sends 13 commands at each of four clock
rates. The [model](../hardware/lumo-slot.h) behaves that way. What the host is
connected to on the board is not known.

A stock guest with this model counts 52 interrupts as well.

### Local API certificate: not emulated

The stock group 215 startup depends on one operation this emulator
cannot reproduce. Stock runs that need a working local API therefore
use a documented change to the guest's files on the disposable card.
That change is a workaround, not emulation.

**What the stock software does.** The launcher waits for the local
`rest` service. Its `lighttpd` server, configured by
`/system/bin/scpl/lighttpd/lighttpd.conf`, opens a loopback listener on
`127.0.0.1:7346` and an HTTPS listener on port 7345. Before the HTTPS
listener can start, a vendor helper (`libteesecuressl.so` and
`libarmorgate.so`) asks the Armor secure task to turn the shipped
3,072-byte `scpl-server.pem` input into the server's certificate. The
secure task reads the SoC fuse port and submits the work to the SX7A
**Turing** unit at `0xf1044000`. A certificate error also stops the
loopback listener, so the launcher never sees the API.

**Kernel check that does not run.** The TV's fuses say that secure boot is on.
Its kernel then starts a signature check shortly after the start, which looks
for a NAND partition that this board does not have, and stops there. It leaves
two idle kernel threads. With blank fuses a guest never starts that check.

**What the emulator supplies.** The fuse port answers with blank data,
so the core no longer waits there. The [Turing model](../hardware/lumo-turing.h)
records the access sequence and timing only. An optional experiment
can end the polling wait. Neither path writes transformed bytes. The
helper still reports success and OpenSSL finds no PEM start line.

**Why it cannot be emulated.** No public programming reference for the
Turing unit has been found, and no public test vector with an expected
output exists. The working TV presents a certificate pinned to that set.
The transform therefore probably depends on per-device keys in fuses or
secure storage. Reading those from the physical TV is outside the
project's safety rules, and they could not be distributed. A model that
invented output would not be the stock operation.

**The guest change.** The private stock harness's internal-listener trial
(`sim/sx7a_setup.py`, `local_only`, in the separate stock checkout)
comments out the whole external `$SERVER["socket"] == ":7345"` block in
that configuration file. The file keeps its length and block alignment.
It runs only on an anonymous disposable copy, and the original block is
restored and verified afterward. The loopback listener, FastCGI
backend, stock binaries, launch scripts and certificate files are
unchanged. Without the HTTPS listener the server never asks for the
certificate, so neither the Turing wait nor the parse happens.
With this change a fresh installation reached the [language page at
normal speed](STARTUP.md#fresh-installation-to-the-language-wizard).

**What is lost.** A TV running this way offers no HTTPS local API on
port 7345, so phones on the LAN cannot pair with or control it. No
measurement here covers that path. Treat results from the changed card
as **stock with the external listener removed**. Never report them as an
unmodified stock run. An unmodified control still fails at the
certificate and is the baseline for that failure.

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
unanswered starts at i2c-1 address `0x4c`, the
[HDMI 1 retimer](#hdmi-1-retimer) that later builds model.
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
write-direction STARTs included 136 at i2c-1 address `0x44`, the missing
sensor, and 12 at `0x4c`, the HDMI 1 retimer.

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

### HDMI 1 retimer

The stock application drives a Parade PS8409 between the HDMI 1 socket and
the receiver. It sits at address `0x4c` on i2c-1, next to the amplifier.
The `8409_mon` thread of `plfApp` starts when HDMI 1 is selected. While the
receiver has no stable picture it reads register `0x90` every half second.
Bit 2 there means that the chip sees a steady clock.

That answer drives the TV's own recovery. Every fourth one in a row puts
the chip in standby for 100 ms. The twelfth pulls hot plug low for half a
second, as if the cable had been unplugged.

Earlier builds had nothing at this address. Each selection of HDMI 1 left a
burst of unanswered requests and I²C errors in the guest log, and the
recovery could not run. [lumo-retimer.h](../hardware/lumo-retimer.h) now
answers. The clock bit follows whether the connected source is sending,
which the receiver model reports before its own lock. With it the stock
software opens the chip, logs no error and leaves no unanswered address on
any I²C master.

| Aspect | Basis |
| --- | --- |
| The chip is fitted | The stock software's board table. A read of register `0x90` on a TV confirms it |
| Address, bus, registers `0x02` and `0x90` | The stock driver's own transfers |
| Other bits of `0x90` | `c4` and `c2` were read on a TV while a source started. The model gives the second without a clock, also with no source |
| Other registers | Not known. Each reads back its last write and starts at zero |
| Standby | Clears the clock bit. The model does not interrupt the picture |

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
- [Qt desktop](../sim/desktop.py) and its [virtual inputs](../sim/sx7a_inputs.py)
- [Synthetic fixtures](../tests/)
