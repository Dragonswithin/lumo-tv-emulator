# Hardware coverage

The emulator uses a shared desktop and a registry of TV hardware profiles.
The first profile models the SX7A 488 board of the VIZIO M60-D1.
Register behavior is an approximation. A guest request or a positive result
from the synthetic driver is insufficient evidence of physical TV support.

| Component | What is modeled | Limits |
| --- | --- | --- |
| CPU and storage | Four Cortex-A9 cores, memory banks, interrupts, timers, SDHCI and eMMC transfers | The boot handoff models the first twelve sectors. Cycle accuracy and complete OS boot remain unverified. |
| Media processors | Separate MIPS display and AV processors with shared RAM and register windows, three [video decoders](#video-decoding-and-scan-out) backed by FFmpeg, PCM sound in and out and the [optical output](#optical-output) | Several older codecs and broadcast input are missing. No protected playback. |
| Memory guard | The [region tables](#memory-guard) of all three memory channels for every requester, and a [list of what no model answers](#what-no-model-answers) | A stopped read gives zeros, by assumption. Sound outputs and scan-out are not checked. |
| Controller | C52 code uploaded by the guest on a [core of its own](#standby-controller), keypad ladders, IR waveforms, power events and panel signals | The bench directly samples the device models. It does not execute the C52 program. |
| Graphics | 2D operations, the parts of the Utgard graphics pipeline that the [stock interface and apps](STARTUP.md#stock-features) use, plane flips and timing | No function calls in pixel programs, which the stock compiler never makes. A chart does not exercise the entire GPU. |
| HDMI 1–4 | Shared receiver, cable sensing, timing, AVI packets, the [HDMI 1 retimer](#hdmi-1-retimer), [late lines](#green-bars-without-game-low-latency), sound status and a [test tone](#hdmi-sound) in PCM, AC-3 or E-AC-3 | One receiver can lock at a time. Synthetic EDID and source choices may exceed real support. |
| HDMI 5 | Separate converter and status path, with the same test tone | Reports sampled rates in whole kHz. No bit-depth readback. |
| HDMI-CEC | The [wire](#hdmi-cec-wire) on the controller's pin, with a virtual playback device or sound bar at any HDMI socket. The stock software finds and controls both | That the [audio return channel](#optical-output) carries the optical signal is inferred. Needs CPU mode. |
| Light sensor and amplifier | Optional JSA1130 I²C transactions, TAS5707 controls, mute and a stereo test | Raw light counts have no lux calibration. The meter scales a register. |
| Panel backlight | [Overall brightness](#panel-backlight) from the level, picture mode, light sensor, HDR state and Clear Action, and the panel's off state. [Local dimming](#panel-backlight) in 64 zones. The viewer dims with both | How the hardware measures the picture is not known. No extra current for HDR peaks. |
| Other connectors | Component, composite, line audio and optical cable state. A card's [optical sound](#optical-output) can be recorded | No analog waveforms. |
| USB | Two external ports with read-only FAT32 sample and update drives in CPU mode | Provisional socket order. The stock player [plays files from a drive](STARTUP.md#usb-media). The updater was not tried. |
| Networking and Bluetooth | Ethernet and WLAN device logic, [internal USB radio](#internal-usb-radio), synthetic LE and Classic devices and an optional per-session [IPv4 uplink](BUILD.md#network-uplink) | Offline by default. The uplink reaches only public IPv4 through user-mode NAT. No physical Bluetooth. A phone cannot [pair or cast](STARTUP.md#phones-cast-and-bluetooth) through it. |

## Internal USB radio

The M60-D1 has a single BCM43569 for Wi-Fi and Bluetooth 4.1. See the
[TV evidence](https://github.com/Dragonswithin/lumo-tv/blob/main/docs/bluetooth.md#what-the-m60-d1-evidence-shows).
The [USB model](../hardware/lumo-wifi.c) starts with Wi-Fi firmware loaded
as `0a5c:0bdc`. On interface 0, the host sends commands by control request
`20 00` with zero value and index and receives events on interrupt IN
`81` in fragments of up to 16 bytes. ACL uses bulk `02` and `82`. Interface 1
offers the voice alternate settings. Interface 2 carries Wi-Fi.

### Measured HCI answers

The TV session read the following replies once on the M60-D1 at 07:00 UTC
on December 30, 2026. Ethernet carried the session and Wi-Fi stayed
connected. Each value below omits the success byte. Both the
[standalone controller](../hardware/lumo-bluetooth.h) and the
[offline lab](../hardware/lumo-hci.h) return these bytes. The device
address remains synthetic.

| Opcode | Field | Measured payload |
| --- | --- | --- |
| 1001 | Local version | `075400070f000423` |
| 1002 | Supported commands | `ffffff03ccffefffffffec1ff20fe8fe3ff78fff1c00040061f7ffff7ff8ffffff3f000000000000000000000000000000000000000000000000000000000000` |
| 1003 | Local features | `bffecffedbff7b87` |
| 1005 | Classic buffers | `fd034008000100` |
| 2002 | LE buffers | `1b000f` |
| 2003 | LE features | `1f00000000000000` |
| 201c | LE states | `ffffffffff030000` |

The HCI and LMP version (7) and manufacturer (15) agreed with the model.
The revision is 0x0054 and the subversion 0x2304. The old model set
both to zero. The chip has a larger command bitmap and more Classic and
LE features. It reports all 42 LE state bits. The bitmap describes the
chip, including commands beyond what the emulator implements. Commands
missing from the bitmap return Unknown HCI Command (01), including LE
address resolution enable (202d) and the private address timeout (202e).
Read Local Supported Commands itself has no bitmap bit.

The old single 508-byte ACL buffer was shared. The TV advertises eight
1,021-byte Classic ACL packets and fifteen 27-byte LE packets, plus one
64-byte synchronous packet. The lab accounts for outstanding ACL packets
per handle against the corresponding shared pool. Number Of Completed
Packets returns credits and disconnect frees any remaining ones. The
512-byte high-speed USB packet size is unchanged. The lab assumes the same
ACL fragment sizes toward the host. Voice data is unimplemented. Buffer
counts specify packets in flight. The maximum number of simultaneous
links has not been measured.

HCI Reset (`0c03`) clears the Bluetooth controller. A whole-device USB
reset also drops Wi-Fi association, queued replies, events and incoming
frames. The reset counter lasts until the next board power cut. Start
the [reset check](BUILD.md#offline-le-accessories) after enumeration,
which itself resets the USB device.

The lab exercises host pairing and encrypted-link permissions in memory.
It models loss by delivering a disconnect with reason `08` immediately.
It cannot measure RF timing, over-the-air ciphertext, the physical link
limit, interference or Wi-Fi throughput. The [Classic lab](BUILD.md#offline-classic-accessories)
simulates inquiry, ACL links, SSP confirmation and in-memory bonds. Both
ends must authenticate with matching keys before enabling encryption
state. It includes SDP, HID control and interrupt channels and an A2DP
sink. The default standalone phone fixture remains
available without the optional Python dependencies.

## Speed of the ARM cores

The TV has four Cortex-A9 cores at 800 MHz. This computer runs most programs
faster, so an animation that is smooth here can stutter on the TV.
**Session → ARM cores at the TV's speed** slows them down
([how to use it](BUILD.md#run-programs-at-the-tvs-speed)). It is off by default.

With the limit each core counts its instructions and waits until the TV would
have finished them ([lumo-core-speed.h](../hardware/lumo-core-speed.h)). Every
instruction takes 1.6 ns, about 1.3 clock cycles. That comes from the TV's own
tools, which ran on an M60-D1 on December 27, 2026, three times each and at
most 3 % apart. The guest ran at half clock speed because the host was busy:

| Work | TV | Without the limit | With the limit |
| --- | --- | --- | --- |
| 100,000 rounds of a shell loop | 1.55 s | 0.46 s | 1.70 s |
| 200,000 pairs of tiny reads and writes | 0.54 s | 0.56 s | 0.61 s |
| 20 copies of a cached 1 MB file | 0.35 s | 0.22 s | 0.35 s |
| Starting 40 programs | 0.58 s | 0.46 s | 0.61 s |
| Searching a cached 1 MB file ten times | 0.31 s | 0.17 s | 0.53 s |
| Clearing 400 MB | 0.22 s | 0.11 s | 0.40 s |

So this is an estimate for ordinary programs. Work that only moves memory
takes up to twice as long as on the TV. Caches and branches are not modeled.
Code that this computer runs slower than the TV stays slow, which **Hardware →
Board → ARM cores** counts. The limit does not cover the media processors.

Lumo TV was timed once on the TV against the emulator. These also differ:

| Action | TV | Emulator |
| --- | --- | --- |
| One 64-bit write to the memory of the screen layer | 127 to 150 ns, so about 0.15 s for a full 1080p page | The same, since the model of [uncached memory](#memory-outside-the-caches) |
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
| ARM cores | The [speed limit](#speed-of-the-arm-cores), if it is on. How often the ARM cores accepted each interrupt line since the boot, with the board's time. |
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

The [H.264 report](#h264-timing-and-memory-traffic) on the same page
comes directly from the optional decoder worker.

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
depending on the input, from the same origin. While HDMI 5 is shown, plane 1 is
not visible, because its picture does not pass the main chip. On the direct path
that holds for all graphics. The [plane checks](../tests/sx7b_flip.c)
cover both sizes and the [desktop checks](../tests/desktop_check.py) both orders.

Plane 1 also accepts a **1280 × 720 ARGB source** on the M60-D1.
The archived profile 488 driver in a private guest programmed the
following layouts for both targets. A row contains 5,120 active bytes.

| 720p source | Bytes between rows | Pitch word | Storage for 720 rows |
| --- | ---: | ---: | ---: |
| Packed | 5,120 | `0x01400140` | 3,686,400 B |
| Top left of a 1080p page | 7,680 | `0x014001e0` | 5,529,600 B |

The [mixer](../hardware/lumo-flip.h) checks both copies of the pitch,
rectangle and address, the graphics pool bounds and the scaling word.
The observed scaling words were `0x02ab02aa` for 1080p and `0x01550155`
for 2160p. The secondary switch's low two bits identify off (0), 1080p
(1), 720p (2) or startup (3). For 720p the host report records the
completed stride in bytes alongside the address. The viewer reads
both around the copy and strips the unused end of each padded row.
It holds the previous image if the pending request has a different layout.

On both planes a page can start at any row inside the graphics pool. The
driver's page switch takes an address in steps of 16 bytes, so a program can
move a finished picture by whole rows without drawing it again.

In an offline guest the driver switched from 1080p to packed 720p,
then padded 720p and back to 1080p. The test hid the overlay before
each change and used separate pages for successive frames. Virtual
HDMI 1 and HDMI 5 used explicit 1080p and 2160p targets respectively.
All 23,961,600 active source pixels and 3,686,400 pixels across sixteen
640 × 360 captures matched the generated quadrants. The guard color
outside the padded image never appeared. All eight hides removed the
overlay. This verifies placement and visibility in the emulator.
The physical scaler's filter, timing and buffer ownership remain untested.

At one exchange per refresh the driver can leave the **next** page
pending for most of the current picture. The [desktop reader](../sim/sx7b_display.py)
uses the last address acknowledged by the mixer while it sees a complete
request for a separate, non-overlapping dynamic page. It verifies the
pixels, address and flip count again before showing the result. The
[viewer](../sim/sx7a_mixer.py) retries both planes once if the flip count
changed during a failed read. It keeps the last stable picture on a torn
descriptor, overlapping pages or another failure. The
[scanout tests](../tests/test_scanout.py) cover both planes.
In a separate synchronous check with one sample per flip, three rotating
1080p pages and a pending request at every sample, Qt capture read all
600 distinct frame numbers in order. The old reader rejected all 600.
An independently timed desktop poll can still miss short frames. In
two offline 720p60 Cast runs, the mixer latched 589 and 595 distinct
numbers out of 600. Before the pending-page fix, a separate 320-pixel
Qt capture saw 46. With that fix, it saw 478. These runs preceded the
bounded retry and used different engine builds with the same latch
logic. Use the mixer count to measure exchanges.

The saved profile 488 driver's `prolx_show_plane` sets local OSD1 bit 2
at `0xf9540840` and global bit 25 at `0xf9541800` to show plane 1. It
clears them in reverse order to hide it.
The emulator reads their mirrors at `0x09540840` and `0x09541800`.
`prolx_is_plane_open` reads the same global word for both planes.
Bit 26 represents the converter primary. Its local enable is bit 2
at `0xf9500040`.

For a full-screen converter overlay, **gate on** means both secondary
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
a 720p or 1080p secondary surface is selected. The counts start over with the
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
| `0x031f` | HDR state of the source. Any HDR also halves the colors of the graphics layer that the converter adds, and SDR restores them |
| `0x0622` | Another factor for that layer, in 1/2048, until the next `0x031f` |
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

The factor of the graphics layer was read in the converter's program and not
measured on a panel. The window shows the layer with it, except on the direct
path, where the main chip adds the graphics. **Panel output** names it while it
is not 100%.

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
completed switch. A 1080p source and the M60-D1's
[720p overlay](#comparing-hdmi-5-layers) can target 1080p or 4K.
The startup plane uses 480 × 270 pixels from the running guest,
centered over one quarter of the panel width and height. No startup artwork
is included in the source tree.

The viewer checks both switch counters around the whole pair of layers.
After a switch interrupts a read it [retries once](#comparing-hdmi-5-layers)
and keeps the preceding frame until a stable pair is available.
The CPU viewer maps the graphics pool read-only and compares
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
in the active image is opaque black. For example, **Black overlay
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

### Memory guard

The SX7 checks every access to RAM. One hub sits before each of the three
memory channels, at `0xf5005000`, `0xf5008000` and `0xf5036000`. The stock
drivers call it **pman**. Its table says which requesters may read, write or
run code in which part of RAM. The requester counts, not the program: the
ARM cores, the display processor, the AV processor, the GPU, the decoders and
each controller have groups of their own. For example, the ARM may write the
buffer for compressed video and never read it.

[lumo-pman.h](../hardware/lumo-pman.h) keeps the table that the stock loader
programs and applies it to all of them. It equals the list read from a running
M60-D1. A stopped read gives zeros, a stopped write is lost, and interrupt 52,
53 or 96 reports it, so the stock kernel prints its own error. That a stopped
access causes no bus error is an assumption, except for writes of the AV
processor. The sound outputs and the scan-out do not ask yet.

**A cached write needs to read.** The ARM's cache fills a line before it
changes part of it. Where a program may only write, that fill is stopped.
On the TV a cached mapping of the video buffer ended in a restart. QEMU has no
cache. The [sx7-memory](../hardware/sx7-memory.patch) patch passes on how each
page is mapped, and the guard takes the first cached write to a line for a
fill. MIPS code carries no such mark.

A second guard, which the kernel calls DCSN, protects
[register pages of secure code](../hardware/lumo-dcsn.h). The model refuses the
pages that the stock kernel itself reaches only through its secure monitor.
What the TV answers there is not measured.

**Hardware → Board → Memory**, or the topic `memory`, lists each stopped
access with its requester, address, count and the program address.

### What no model answers

Most registers are plain storage in the emulator, and an address with nothing
behind it reads as zero. On a TV the same can hang a bus or restart the board.
The topic `memory` therefore also lists:

- accesses to addresses without memory or registers, with the program address,
- register blocks that neither the stock system nor Lumo is known to use,
- registers in a page that a program maps as ordinary memory. On a TV such
  writes can be lost, merged or late,
- work that a decoder or the 2D engine left out, and why,
- a stop of the display or AV processor through its run bit, because the model
  lets it go on,
- the engines' own warnings.

An empty list does not prove that a program will run on a TV. These parts
are known to differ:

| Subject | In the emulator |
| --- | --- |
| Speed of the ARM cores | A fast computer runs them faster than the TV does. [An option](#speed-of-the-arm-cores) holds them to an estimate. Without it, only [uncached memory](#memory-outside-the-caches), the GPU and the decoders take the TV's time |
| Caches | None. Forgotten cache maintenance goes unnoticed |
| Reference frames | FFmpeg keeps its own copies. A frame store that is overwritten or given back too early does no harm here and damages later pictures on a TV |
| Chromecast page without a movie | In the mode that keeps the line for a movie, the main chip sends the page as 1080p over 2 lanes. A TV stayed black over 2 lanes there, so it probably sends 2160p over 8 at once. Its own answer about that source was not read |
| VP9 | Frames that the TV's driver sets up wrongly come out right. The topic `memory` counts them |
| Faults of the GPU | No MMU faults and no full polygon heap |
| Dolby Vision | No source, no metadata extractor and no mapping. The fuse that allows it is not set |
| HDR on the panel | The display firmware computes its curve. The window shows the picture without it |
| Storage and network | No transfer errors. The Ethernet counters stay zero |
| Sensors | CPU temperature and faults on the I2C buses are not modeled |
| Power-on | Memory is empty, not random |
| CEC | A device that never answers or answers late is not modeled |

### Memory outside the caches

The display layer, the buffers of the media processors and those of the GPU
are mapped without a cache. There an ARM core of the TV is slower than
ordinary memory by more than a factor of ten. The
[model](../hardware/lumo-uncached.h) makes each such access take the TV's
time. It was fitted to readings from an M60-D1 in December 2026:

| Access, 8 bytes | TV | Model |
| --- | ---: | ---: |
| Store to an own mapping of the display layer | 127 to 148 ns | 143 ns |
| `write` call to the same layer | 25 to 30 ns | 27 ns |
| The same call from four cores together, each | 29 ns | 24 to 29 ns |
| Read of the display layer | 75 to 93 ns | 90 ns |

A program that draws with plain stores looks fast without this model and
misses every refresh on the TV. The price depends on the memory type of the
mapping. That it holds for all RAM is an assumption. Stores wider than eight
bytes cost as much as several of eight. On the TV, 32-byte Neon stores were a
third faster.

### Reading a decoded picture

Set `LUMO_READBACK=1` before guest start and look under **Hardware →
Board → Memory** or run the [sideways check](SIDEWAYS.md#estimate-picture-reads).
The [decoder](../hardware/avd-engine.c) publishes the physical range of
each H.264 picture from frame ready to store release. It includes both
planes and their row padding and excludes the firmware record. The
[ARM patch](../hardware/sx7-readback.patch) identifies the load instruction
even when the translator splits it into many memory accesses. The
[counters](../hardware/lumo-readback.h) add the actual uncached bytes by
core. The ordinary engine emits no extra load tags and keeps its usual
memory timing. Profiling adds no second wait.

The December M60-D1 measurements used decimal MB/s. The [estimate](../sim/readback.py)
uses 20.7 for individual words, 145 for eight-word LDM or a 32-byte
vector load and 141 for a 64-byte vector load. Consecutive 32-byte loads
count separately. Other individual loads use the word price. Other block
lengths use a range from 20.7 to 145. Each core's times add. The
estimate assumes full overlap between cores and takes at least the time
to read all the bytes at 285 MB/s on two cores or 401–420 on three.
Four cores get the same ceiling as three by assumption.

For 3,133,440 bytes at 1920 × 1088, a single core takes an estimated
151.37 ms one word at a time or 21.61 ms in 32-byte bursts. **MISSED**
means even the fast estimate exceeds 33.3 ms. **Uncertain** means the
range crosses that limit. The last 1,023 records retain held frames.
Live records can still grow. Repeated reads of the same paused picture
accumulate until store release, including separate acquisitions. Counts
exclude cached mappings, other processors, rotation arithmetic, output
stores, scheduling and contention with other bus users. The estimate
cannot establish the time from GetFrame to ReleaseFrame or the final
display rate. A migrating thread can look like several concurrent readers.

```sh
~/AIControl/scripts/project_step.py env LUMO_CHECK_READBACK=1 python3 -B -m unittest tests.test_readback_arm
```

### ARM engine

QEMU translates the guest's ARM code for the host and keeps the TLB in
software. With the stock software most of the host's time went into the work
around the translated code. Five patches reduce that work. They are meant to
change nothing for the guest but the speed. A sixth,
[sx7-memory](../hardware/sx7-memory.patch), is for accuracy: it serves the
[memory guard](#memory-guard) and the price of
[uncached memory](#memory-outside-the-caches), and lets an unaligned access to
such memory fault as on the processor. A seventh,
[sx7-core-speed](../hardware/sx7-core-speed.patch), counts instructions for the
optional [speed limit](#speed-of-the-arm-cores).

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
  texture. That was one cause of YouTube's black first page. A single
  textured reload with this flag also preserves pixels outside the
  destination rectangle **within** edge tiles. In the ARM guest an
  off-center 1,171 × 837 copy used one such rectangle, no vertex list
  and zero for both heap bounds. The old tile rule alone lost 135 of
  1,536 sampled channels. Clipping each store to the destination passed
  all 1,536, and another 1,536 with a different source origin. The
  [command checks](../tests/sx7a_primitives.c) continue to require a
  heap for vertex work.
- **Bounding box.** Flag bit 1 limits the output to the box in frame words
  10 and 11, for a linear image whose size is not a multiple of 16.
- **Averaging.** Setting `0x1100` averages 2 x 2 pixels into one. The driver
  builds the next level of a texture pyramid this way.
- **Component order.** Flag bit 2 exchanges red and blue on output.
  The M60-D1 driver separately packs the clear color with red in the
  low byte. For RGBA (19, 119, 201, 255) the ARM guest submitted
  `0xffc97713`. The raster uses `0xff1377c9` before blending. This
  applies both to [draws over a clear](../tests/sx7a_raster.c) and to
  a clear with no draws. Treating the raw word as a raster pixel
  reversed red and blue wherever the background showed through.

A frame that is interrupted continues from saved images. The driver draws
the saved color as a texture, and the saved depth and stencil as a texture
of raw Z24/S8 words with a state that sends the words to the depth and
stencil buffer. The model copies those words unchanged. Xumo Play depends
on this. The driver's reload program also leaves the texture coordinate in
a register that nothing reads. The model refused that at first, and the app
went black after its start screen.

### Time of a GPU job

The model draws a pass as fast as the computer can and then holds the interrupt
back until the TV would have finished. [lumo-gpu-time.h](../hardware/lumo-gpu-time.h)
adds up the pixels times the instructions of each shader, the bytes of the
textures and the tiles that are stored. The prices were fitted to one program
that ran on an M60-D1 in December 2026:

| Whole picture in 1080p | TV | Model |
| --- | ---: | ---: |
| Controls: 0.97 million blended pixels from small textures | 6.55 ms | 6.1 ms |
| Upload of a picture and a blended layer | 9.63 ms | 9.2 ms |
| Second pass that reloads its target first | 21.5 ms | 20.8 ms |

Vertex shaders and the fixed time of a job are guesses. Small triangles that
touch many tiles cost more on the TV. Heavy shaders take a computer longer than
the TV. The topic `gpu` counts these late jobs. Run such a program with a slower
clock before you judge its speed.

### Sharing finished graphics on the M60-D1

These results apply to the saved M60-D1 DirectFB build. The tests ran
in an isolated emulator with generated graphics and the owner's driver.
They measure pixel correctness and buffer reuse. They give no physical
timing, cache-coherency or safety guarantee.

#### Sharing textures within one process

Two GLES2 contexts on one EGL display drew six
changing 1920 × 1080 patterns per route. A private instrumented build
compared every translated 4 KiB page of the producer's color output
with the consumer's texture, in order, including the first byte offset,
pitch and tiling. Every page matched on every handoff.

| Producer | Consumer | Matching pages per frame |
| --- | --- | ---: |
| Texture attached to a framebuffer | Same texture name in a shared context | 2,040 |
| Texture attached to a framebuffer | EGLImage bound in an independent context | 2,040 |
| RGBA8 renderbuffer | EGLImage bound in an independent context | 2,040 |
| Bindable RGBA pbuffer | `eglBindTexImage` and `eglReleaseTexImage` | 2,025 |

The tiled images pad the height to 1,088. The linear pbuffer has 1,080
rows. The test created each [EGLImage](https://registry.khronos.org/EGL/extensions/KHR/EGL_KHR_gl_image.txt)
once and bound it with [`glEGLImageTargetTexture2DOES`](https://registry.khronos.org/OpenGL/extensions/OES/OES_EGL_image.txt).
It waited on an [EGL fence](https://registry.khronos.org/EGL/extensions/KHR/EGL_KHR_fence_sync.txt)
after drawing and finished the consumer before reusing the source.
Four premultiplied patches with alpha 0, 63, 128 and 255 were composited
over an opaque texture. All 384 sampled channels matched within one
level. The test only read back samples to check the final result.

Both EGLImage sources also worked through an
[external texture](https://registry.khronos.org/OpenGL/extensions/OES/OES_EGL_image_external.txt)
in the independent context. The ARM driver declared three texture slots
but supplied a descriptor only in the first. The RGBA branch used that
slot, matching all 2,040 pages on each of six frames per source. The
[interpreter](../hardware/lumo-general.h) now leaves null slots empty.
An executed fetch from an empty slot still [fails](../tests/sx7a_pixel.c),
as does a malformed nonzero descriptor. The external texture requires
an existing EGLImage. It provides no new way to import a window.

As a control, copying a linear pbuffer into a shared tiled texture with
`glCopyTexSubImage2D` produced the same sampled colors. The extra pass
read the 2,025 linear pages and wrote a separate 2,040-page texture.
Over six frames the GPU wrote 149,299,200 bytes across all passes,
compared with 99,532,800 for direct binding. These are write counts.
They exclude texture reads.

The four routes also worked in a single restricted renderer with
Lumo's DirectFB window adapter. The producer updated its controls
five times while the consumer drew 18 changing synthetic movie frames
per route. The consumer flushed, swapped and waited for the controller
to release the completed slot before reusing the controls. The test
observed the three rotating window slots directly, without sending
them to a display. All 149,299,200 output pixels matched exactly. Each
previous slot stayed unchanged. The consumer read the same controls
pages on all 72 frames, including frames between updates. There were
92 completed GPU passes, no rejected jobs and no 2D copies.

For this design, both graphics jobs must run in the same process.
The browser can remain isolated. If it produces pixels itself, getting
those pixels into the renderer still costs a transfer. Only subsequent
reuse inside the renderer was demonstrated.

#### Switching window sizes in one context

Two DirectFB windows used
the same EGL display, configuration and GLES2 context, with separate
sets of three buffers. The adapter supplied each surface's size, row
pitch, next address and flip identity independently. The renderer
selected the same surface for reading and drawing with `eglMakeCurrent`,
set the viewport and scissor, drew, flushed and swapped. Each surface
kept its own rotation through slots 2, 0, 1. Switching windows preserved
all five other pages on every swap. All 24,652,800 active pixels matched
over 18 frames. An instrumented repeat checked the output mappings of
all 72 pixel processor jobs.

| Window and drawing area | Tiles touched by drawing | Tiles submitted for output | Color bytes written per swap |
| --- | ---: | ---: | ---: |
| 1080p, whole window | 8,160 | 8,160 | 8,294,400 |
| 1080p, 720p viewport and scissor | 3,600 | 8,160 | 8,294,400 |
| 720p, whole window | 3,600 | 3,600 | 3,686,400 |

The driver left the [skip-untouched flag](#tile-write-back) clear in
all three cases. Each of the four scissored clears and draws changed
all 1,152,000 pixels outside the 720p area of the reused 1080p page.
The guest reported `EGL_BUFFER_DESTROYED` for the window. Keep the
two sets of pages disjoint. A smaller [scanout rectangle](#comparing-hdmi-5-layers)
alone did not reduce the GPU's write traffic in this test.

**A pause on the fourth swap.** Leaving both windows alive exposed
a driver wait. A separate test submitted 28 frames with four switches
and acknowledged each flip immediately. The fourth flip after each
switch took 1,478 to 1,487 ms. The calls to `eglMakeCurrent` and
`eglSwapBuffers` had already returned. The emulator's pixel processor
completion counter paused, and the driver's notification thread was
asleep in the kernel. This happened with no browser, movie or scanout.

The saved DirectFB driver keeps a software job for the displayed buffer
of each surface. Its callback replaces that job on the next flip of
the same surface. The driver attaches the job's fence to the buffer.
The kernel module schedules the oldest pending software job's timeout
after 150 ticks. A private adapter counted the driver's ordinary calls
and results without issuing extra commands. Every swap started a type 1
job. On each of the three returns to an earlier window the delayed
signal for that window's last job returned `ETIMEDOUT`. The other
signals succeeded. The wait coincided with the first reuse of a slot
on the incoming three-buffer window.

With the same sequence, releasing the inactive EGL surface cleared
the held job. After acknowledging the old flip, bind the incoming
surface for reading and drawing, destroy the outgoing EGL surface
and keep the context. Recreate the surface when returning to that
window. The fourth flips then took 1.39 to 4.16 ms with no timeouts.
The adapter kept the two sets of backing pages allocated and disjoint.
Destroying an EGL surface does not establish that a display controller
has stopped scanning a page.

In a 52-frame repeat with 12 switches, the driver cleared both native
pointer fields on destruction and requested a new window on each
recreation. The adapter restarted the rotation for that window.
Every group of four flips used slots 2, 0, 1, 2. All 80,179,200 active
pixels matched and the other five pages stayed unchanged on each flip.
These timings apply only to the offline guest. No emulator timeout
or completion rule was changed to remove the pause.

#### Native pixmaps and direct import between processes

A texture name or an EGLImage in
one process does not give another process a handle to the display page.
No supported zero-copy import of a completed window page into another
process's texture was found. This conclusion is specific to the saved
ARM `libMali` and its DirectFB backend. The following checks distinguish
what the guest advertised from what the driver actually implemented.

- The guest reported `EGL_KHR_image_pixmap`. Of 17 EGL configurations,
  11 set `EGL_PIXMAP_BIT`, including nine with ES2. The test passed each
  of the two adapter surface handles to both `eglCreatePixmapSurface`
  and `eglCreatePlatformPixmapSurfaceEXT` for all 17 configurations.
  All 44 attempts on the advertised configurations returned
  `EGL_BAD_NATIVE_PIXMAP`. The other 24 returned `EGL_BAD_MATCH`.
  The image and copy calls on one handle returned `EGL_BAD_PARAMETER`
  and `EGL_BAD_NATIVE_PIXMAP`, respectively. Attempting to bind the
  idle second window with `eglBindTexImage` gave `EGL_BAD_SURFACE`.
- The two handles alone cannot establish what happens for every pixmap.
  Tracing
  `_egl_create_image_KHR_pixmap` through the platform callback table in
  the disassembly and decompilation shows why every pixmap fails.
  The ARM instructions in `__egl_platform_pixmap_valid_directfb`
  set the return register to zero and return immediately. There is no
  load or branch that depends on the handle. Image creation fails
  with `EGL_BAD_PARAMETER` before it can use
  `__egl_platform_pixmap_egl_image_compatible_directfb`, which returns
  one. The ARM relocation entries for `eglCreatePixmapSurface` and
  `eglCopyBuffers` also lead to that validity check before their own
  compatibility checks. When reached, its failure in those paths gives
  `EGL_BAD_NATIVE_PIXMAP`. The exported `eglCreatePlatformPixmapSurfaceEXT`
  wrapper calls the same internal surface constructor. The DirectFB
  mapping and GPU access callbacks also return zero.
- On the initialized guest display, a read-only check compared 14 active
  platform callback addresses with their exported DirectFB functions.
  All 14 matched before and after the 68 surface attempts, including
  the pixmap validator and the image, surface and copy compatibility
  checks. The probe did not call private driver functions.
- The target dispatch in `_egl_create_image_KHR` routes native pixmaps,
  2D textures, the six cube-map faces and renderbuffers. It rejects
  other targets. The guest did not advertise [DMA-BUF import](https://registry.khronos.org/EGL/extensions/EXT/EGL_EXT_image_dma_buf_import.txt).
  Both `_egl_memory_import_buffer_from_fd` and
  `_egl_memory_import_buffer_from_name` return no buffer. Their
  corresponding exporters return −1. The internal
  `mali_egl_image_get_buffer_secure_id` gives no usable handle.
- Despite their names, the private external-memory and UMP image helpers
  provide no demonstrated way to pass a window page between processes.
  The storage reuse branch in `mali_image_create_from_ump_or_mali_memory`
  expects a live driver memory object and updates its reference count.
  The CPU memory branch of `mali_image_create_from_external_memory`
  allocates a surface.
- `_egl_create_pbuffer_from_client_buffer` returns no surface. This is a
  different entry point from creating and binding the driver's own
  pbuffer above. The window path maps framebuffer memory for display
  output. That mapping alone gives a second process no texture object.

To repeat the static check, set `MALI` to the path of the local ARM
library used by the guest. These commands only read the file.

```sh
readelf -Ws "$MALI" | grep -E ' __egl_platform_pixmap_valid(_directfb)?$'
llvm-objdump --disassemble-symbols=__egl_platform_pixmap_valid_directfb "$MALI"
```

In this build the first symbol is a four-byte callback slot. The
`_directfb` symbol is an eight-byte function that clears `r0` and
returns. To check the live binding in a guest with an initialized EGL
display, compare the pointer **stored in** the first symbol with the
address of the second, using `dlsym` for both lookups. A different
binding or a different function body requires a fresh check.

#### A GPU copy between processes

A private guest test used two separate ARM processes and six adjacent
1080p pages reserved for the experiment. Both processes had access to
the controls pages by design. The test used the graphics driver and a
temporary extension of the DirectFB adapter. A synthetic controls
producer stood in for the browser.

The consumer kept a separate address counter for each window. The
driver used the third address it discovered as the first back buffer.
The table numbers pages within the test allocation. Each page held
8,294,400 bytes at a row pitch of 7,680 bytes.

| Consumer window | Pages in discovery order | First back buffer |
| --- | --- | --- |
| Movie output | 3, 4, 5 | 5 |
| Read controls slot 0 | 1, 2, 0 | 0 |
| Read controls slot 1 | 2, 0, 1 | 1 |
| Read controls slot 2 | 0, 1, 2 | 2 |

1. The controls process finished drawing a page. Its DirectFB flip waited
   for the controller to release the page.
2. The movie process had one output window and three additional window
   surfaces used only for reads. Each exposed a different slot of the
   controls ring as its back buffer. All offsets were fixed in advance.
3. The controller passed the completed slot number to the movie process.
   With the movie window as the draw surface, the renderer selected that
   slot's [read surface](https://registry.khronos.org/EGL/specs/eglspec.1.4.pdf#page=52)
   and called `glCopyTexSubImage2D` into its own texture. It restored
   the movie surface for reads, blended the texture over the movie,
   flushed and swapped.
4. When the movie's flip callback reported its slot, the controller
   released the controls page. Later movie frames reused the texture
   until the next update.

Seven controls updates at irregular intervals over 18 movie frames cost
seven extra GPU passes. A run recorded 32 passes and 265,420,800 bytes
written. Neither process read back the controls pixels or uploaded the
page through the CPU. There were no 2D commands. A private trace checked
all 171 mappings in three runs. The two processes used different GPU
page tables. Each copy read all 2,025 pages of the selected linear source
and wrote 2,040 separate tiled pages. Every following draw sampled those
tiled pages until the next copy.

Six runs on the standard emulator matched all 108 expected frames.
Deliberately choosing the previous controls slot on one update changed
all pixels on precisely the two frames before the next update. Eight
further runs made the producer overwrite all three pages immediately
after each release. The last three movie pages of every run still matched
the retained controls.

An early experiment saw an unexpected 4 MiB change to a previous movie
page. A further 16 runs compared all six pages at GPU completion and
checked them between submissions. They varied the delays after producer
and consumer flips, including zero added delay, and repeated the stale
slot control four times. All 912 mappings and 829,440,000 output pixels
matched over 512 completed passes. The unexpected change did not recur.
Its cause remains unresolved.

The consumer never drew into or swapped a controls window. Selecting
one as `EGL_READ` did not establish write protection. The checks
found no unexpected change to the sampled controls pages, but did
not isolate writes during window creation, rebinding or destruction.
The experiment did not cover two rings separated by memory owned by
another renderer.

The [window copy regression](../tests/sx7a_primitives.c) uses synthetic
page tables, a read-only view of the source and a private tiled texture.
It changes the mapping on each update and checks every texel after
overwriting the producer's page. It needs no driver or firmware.

This demonstrates a GPU copy in the emulator. It relies on the adapter's
specific page mapping and on the controller keeping both processes in
step. [EGL buffer swaps](https://registry.khronos.org/EGL/specs/eglspec.1.4.pdf#page=59)
alone do not guarantee the contents of a reused back buffer. The test
does not establish cache visibility, permission to share these pages,
or the speed and safety of this arrangement on a physical TV.

#### A separate 2D engine

Two isolated ARM window processes rendered
premultiplied controls and an opaque movie into separate sets of three
pages. A test controller used the archived 2D library and private
surface descriptors. It blended into a completed movie page before
releasing it. No application copied the controls through CPU memory
or uploaded them as a texture. The test used no extra display plane.

- Holding the controls page until all reads finished worked for 18 movie
  frames. Delaying acknowledgement also blocks the producer.
- Copying each of five controls updates to an exclusively reserved page
  with the 2D engine allowed earlier acknowledgement. The test waited for
  the copy to finish, released the producer and forced three more flips
  to overwrite the original page **before** using the saved copy.
  All 24 blends completed over 18 frames, covering whole pages, an
  off-center crop and pairs of horizontal strips. All 111,974,400 pixels
  checked across the overwritten source, saved copy and destination
  matched. The previous movie page stayed unchanged.

The 2D engine still moves data. Copying a 1080p page requires 8,294,400
bytes read and the same amount written. Assuming two reads and one
write per pixel, a full blend at 30 fps moves about 746 MB/s. Restricting
it to two full-width strips of 180 and 360 rows halves that estimate.
These are byte counts before any caching or skipped pixels. In the
retained-page experiment the model reported 315,187,200 bytes written
by 38 GPU passes and 407,232,360 bytes of traffic from 29 2D operations.
Both matched the expected counts from the source and destination sizes.
The emulator completes the 2D operations synchronously and uses
provisional blend factors. The [H.264 worker](#h264-timing-and-memory-traffic)
can include this traffic when a shared bus limit is set.

The saved kernel driver handles page management and display flips.
The review found no
checked rectangle-blend request equivalent to the library's command
submission. This experiment establishes a model capability. It supplies
neither a deployable library nor an allocation contract for a TV.
The [retained overlay test](../tests/sx7a_draw.c) exercises the copy,
overwrite and blend in synthetic memory without any vendor software.

### Frames in two geometry jobs

A page can read what it has drawn before its frame is complete. CSS
`backdrop-filter` does so to blur what lies behind an element. The stock
driver then splits the frame:

1. The first geometry job ends by saving six registers of its primitive
   list, among them the bounds of the heap.
2. The pixel processors draw this part, and the page reads it.
3. A second geometry job names the same tile lists, loads the registers and
   adds its draws.
4. The pixel processors draw the whole frame again, with both parts.

The hardware appends to tile lists in memory. The
[model](../hardware/lumo-commands.h) has no such lists. It keeps the draws of
a job that saved its registers until another job goes on with them or a new
frame uses the same lists. The driver's commands were read from a stock guest
with a blurred page. Before that, the model refused the first job and the
page lost its graphics. The [split frame check](../tests/sx7a_resume.c) needs
no driver.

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
  2,000 generated programs. They also exercise a reciprocal after a
  minimum or maximum of opposite signed zeros. Both evaluators now
  retain the sign of the second operand on ties. Interchanging the
  operands can change a black channel to white.
- **Three-plane video.** [lumo-planar.h](../hardware/lumo-planar.h)
  recognizes a straight-line program that samples three 8-bit luminance
  textures at the same coordinates, applies offsets and a color matrix,
  and writes opaque pixels. Lumo can use this to display software-decoded
  I420 video. The model follows the decoded instructions to recover the
  sampler order, offsets, coefficients and order of addition. It filters
  each plane separately, rounds to a byte on each axis and looks up the
  floating-point products of those bytes. The next draw rebuilds the
  tables and rows, even if it uses the same textures.

  This optimization requires a rectangle with integer corners, unit UVs
  along the axes, clamp-to-edge sampling, one texture level and a plain
  color write. Other draws still use the interpreter. Both paths charge
  the same instruction budget, including quads touched by both triangles.
  The **Graphics** counters record an accelerated draw as a rectangle
  group with a general shader. The GPU worker still completes the job
  and raises its interrupt through the usual path. Its time depends on
  host load and cannot predict the panel rate of the physical TV.

  The [planar checks](../tests/sx7a_planar.c) compare every pixel and
  the remaining budget against the interpreter for 512 generated cases,
  noncontiguous pages and programs that must fall back. A separate
  offline M60-D1 guest ran the same commands through both paths on color
  ramps, covering full and limited range BT.601 and BT.709. All 36 draws
  matched across 52,992,000 output pixels and both paths charged the
  same number of instruction bundles.

  A separate browser playback check used the same three-second 24 fps
  H.264 clips with numbered frames before and after this change. At
  normal clock speed the 720p clip went from 4 to 71 distinct frames
  on the virtual panel and 1080p went from 4 to 63. The browser handed
  off all 72 in both runs with the new engine. At 1080p only 63 video
  draws reached the GPU and all 63 appeared on the panel. These are
  single runs with software decoding in the guest. They measure a
  different path from the [stream decoder](#h264-timing-and-memory-traffic).
- **Color corrections.** A program can read the color that its pixel
  already has (`GL_ARM_shader_framebuffer_fetch`) and nothing else. A
  browser draws such a triangle over a whole page. The result then depends
  only on that color, so [lumo-recolor.h](../hardware/lumo-recolor.h) runs the
  interpreter once for each color and looks the others up. The
  [check](../tests/sx7a_recolor.c) compares 2,000 generated programs with the
  interpreter pixel by pixel.
- **RGBA overlays.** A plain `texture2D(image, uv)` on a rectangle
  can reuse the [row filter](../hardware/lumo-raster.h) while keeping
  the texture's alpha. This requires all four sample channels in order,
  coordinates from the first varying, integer corners, a single RGBA8888
  level and clamp-to-edge. A full image can use nearest or bilinear
  filtering in either direction. For a crop or coordinates beyond the
  texture edges, the renderer bounds the rounding error at each sample
  center and checks that the texels and interpolation weights stay
  the same throughout that range. If the
  minification and magnification filters differ, it also checks the
  distance to the filter threshold, including the descriptor's bias.
  Uncertain cases keep the original expression evaluator. Both paths
  charge the bounds of each triangle separately, including the extra
  samples used to choose a filter.

  The [blend unit](../hardware/lumo-color.h) can also combine
  premultiplied RGB while keeping the destination alpha. The alpha
  test still uses the source alpha. In **Graphics**, the optimized
  overlay adds one to both **Rect groups** and **General shader** per
  strip. Keeping destination alpha also increments **Combined**.

  The [expression checks](../tests/sx7a_fragments.h) compare pixels
  and remaining work for 512 combinations of layout, channel order,
  blend, clipping, orientation and filtering, including an extended
  edge with matching and mixed filters. They also cover short budgets
  and fallback draws. Run `make gpu-bench` to compare both renderers on
  two 1080p strips and three overlays reduced to fit a 720p window.
  The times cover host CPU work for
  rasterization and blending. They exclude guest uploads, buffer
  exchanges and panel refresh.

  One ARM guest drew a premultiplied BGRA texture over a changing
  background. Each median below covers five warm commands through
  the DirectFB flip callback. A separate instrumented run compared
  both renderers on the same commands. All 110,592,000 bytes and
  the remaining work matched across 30 frames, including the first
  draw of each case.

  | Texture and destination | Minification / magnification | Before | After |
  | --- | --- | ---: | ---: |
  | 1920 × 756 to 1280 × 504 | Linear / nearest | 63.76 ms | 6.44 ms |
  | 1919 × 757 to 1279 × 505, half-texel offsets | Linear / nearest | 63.53 ms | 5.29 ms |
  | 1920 × 756 to 1280 × 504 | Linear / linear | 5.45 ms | 6.01 ms |
  | 1920 × 756 to 1280 × 504 | Nearest / nearest | 9.84 ms | 9.19 ms |
  | 1919 × 757 to 1279 × 505, half-texel offsets | Nearest / linear | 58.36 ms | 9.49 ms |

  **Extending the last column.** When the right side of each row
  repeats one pixel, the producer can store a shorter texture and use
  clamp-to-edge to repeat the final column. The coordinate limit uses
  source texels on each axis. A 512-column texture with U running from
  0 to 3.75 and a 1024-column texture ending at 1.875 both cover 1920
  source texels. The earlier limit of two texture widths sent the first
  case through the slower triangle path. The new limit of 8192 texels
  keeps the same worst-case interpolation bound as two maximum-width
  textures. Uncertain samples still use the triangle path.

  A guest tested both widths at 720, 724 and 756 rows with nearest
  sampling at 1080p and linear sampling at 720p. The 724-row case
  covered 483 output rows with V ending at 724.5 / 724. All 48 frame
  hashes matched the previous build. A second run compared all
  287,539,200 output bytes and the work charged for each draw against
  the triangle path. All matched. With 512 × 756 stored texels, the
  median of three warm commands through the flip callback fell from
  120.39 to 12.77 ms at 1080p and 54.14 to 4.95 ms at 720p. Host load
  affects these times. Both builds still showed the separate
  [pause when switching windows](#switching-window-sizes-in-one-context).

  In a separate offline M60-D1 guest, the same browser player with
  premultiplied blending took a median 83.48 ms to draw a frame with
  both strips visible before the change and 18.54 ms after it. With
  the strips hidden the medians were 14.72 and 15.07 ms. Both runs
  had zero rejected draws. The operator pressed Left at slightly
  different times, so the runs covered different numbers of frames.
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
| Stream decoder: command and message rings, stream tables | [avd-engine.c](../hardware/avd-engine.c), a separate sandboxed process | One worker thread. [H.264](#h264-timing-and-memory-traffic) has decode time and bus contention. MPEG-2 and MPEG-4 have neither |
| Stream decoder: frame stores | [avd-stores.h](../hardware/avd-stores.h) in the decoder process | |
| HEVC decoder: run control and interrupt 33 | [lumo-vdsp.h](../hardware/lumo-vdsp.h) in the AV core | Behavior inferred from the firmware |
| HEVC decoder: task databases, queues and frame regions | [avd-vdsp.h](../hardware/avd-vdsp.h) in the decoder process | [Upper limit of the speed](#speed-of-hevc-and-vp9). HDR10 brightness, but no dynamic HDR metadata, error reports or input from the hardware demultiplexer's own queues |
| VP9 decoder: start, result, identity and interrupt 30 | [lumo-g2.h](../hardware/lumo-g2.h) in the AV core | The largest picture size is inferred |
| VP9 decoder: frame registers | [avd-g2.h](../hardware/avd-g2.h) in the decoder process | [Upper limit of the speed](#speed-of-hevc-and-vp9). Display output only, eight bits. No tiled reference frames, motion vectors, segment maps or symbol counts |
| Pixels | FFmpeg's libavcodec, through [avd-codec.h](../hardware/avd-codec.h) | MPEG-2, MPEG-4 part 2, H.264 and [VP8](../hardware/avd-vp8.h) in the stream decoder, HEVC and VP9 in theirs. All but VP9 bare or in PES packets ([avd-pes.h](../hardware/avd-pes.h)). No captions, VC-1, AVS, RealVideo, VP6 or JPEG |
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

A player finishes an H.264 stream with an Annex B end-of-stream unit
(`00 00 01 0b`, with a stop bit or zeros behind it, as the firmware writes
it). The end bit in the configuration counts only if it is there when the
stream starts. The decoder's own program reads that word for its start, its
decode and its release command, and takes the end bit only from the first.
The firmware sets the bit when a movie is over and leaves it there over a
flush, so it says nothing about the next movie in the same stream.
When the ring runs out, either one releases the last picture held by the
parser. Its timed completion releases any remaining reordered frames,
even if the player never asks for an end reply. An empty ring by
itself, a split marker or an end-of-sequence unit alone leaves the request
waiting for more input.

For MPEG-2 and MPEG-4 the model reads the current end bit when input
runs out. Setting it after a low-input event releases the last picture.
The next decode request reports the end of the stream (`0x666`).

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

VP8 has no start codes. Whoever fills the ring puts sixteen bytes with a
start code and a length in front of every picture, as the Linux driver for
the same decoder does ([avd-vp8.h](../hardware/avd-vp8.h)). A picture comes
out only when the next one is decoded or another stream begins, and
nothing else ends a stream. A hidden picture counts as decoded, and at its
turn the decoder reports `0x100` in place of a frame store. No side can be
longer than 2048, and the reported rate is always 30. All of this was read
in the decoder's own program and has not been compared with the TV. On
older versions of the block that program also refuses some pictures, such
as those that are wider than 512 and divided into segments. The model takes
them, because nobody knows the version in this TV.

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

#### H.264 size limits

For AVC and MVC the M60-D1 allows up to 120 columns and 68 rows of
16 × 16 blocks. The [size check](../hardware/avd-frames.h) uses the coded
size before cropping, even when the stream changes size. The core program
allows 160 columns on version 7 alone. Its slice reader also limits a
picture to 8192 blocks. The model selects the ordinary 120-column limit
because the TV stalled on a stream 139 columns wide.

| Movie | TV observation | Guest with 90 generated pictures at 15 fps |
| --- | --- | --- |
| 1920 × 1080 | 90 decoded | 90 decoded and shown |
| 1080 × 1088 | 90 decoded | 90 decoded and shown |
| 1080 × 1104 | No event, no picture | 45 sent, none decoded or shown |
| 2224 × 1088 | 46 sent, one decoded, none shown | 46 sent, one decoded, none shown |

The model counts one lost decode when the first sequence exceeds only
the width limit. That generalization comes from the last case. Other
refusals stall before a picture event. Either way, the decoder returns
no frame and stops consuming input until a flush or restart. How much
input queues up depends on the sender. The Memory monitor records the
coded size of the first refusal. The [tests](../tests/test_avc.py) also
cover a midstream change to 1104 lines cropped to 1088 and the flush
that allows decoding to resume.

#### Reading an H.264 picture back

The AV firmware in the guest handles all three calls. The decoder writes
linear 8-bit luma rows and interleaved CbCr rows of the same pitch into
the stores it shares with the ARM. The firmware holds a store until its
readers let go. The host window uses those same rows.

1. Ask `AVCore_GetVideoMode(0, shared_address, 0x5c)` for 23 words. Words
   2 and 3 give the visible width and height. Take the byte pitch from
   `(words[6] >> 6) & 0xffff`. For a 318 × 174 movie, words 0 and 1 said
   720 × 480 while the actual pitch was 384.
2. On success `AVCore_VideoGetFrame(0)` returns 1 in word 0. Map the ARM
   physical addresses in words 1 and 2 read-only through `/dev/hidtvreg`.
   Copy the visible bytes of each row, with half as many rows for CbCr.
3. Always give word 5 back to `AVCore_VideoReleaseFrame(0, number)` after
   a successful acquisition, including when mapping or copying fails.

In a disposable M60-D1 guest, a generated 1280 × 720 H.264 clip at 15 fps
showed 60 of 60 pictures at both 1280 and 1920 bytes per row. One capture
while playing and two while paused at each pitch matched all 1,382,400
visible bytes of FFmpeg's NV12 frame. Each stayed unchanged during a
185 ms hold. All six releases succeeded. The [decoder test](../tests/test_avc.py)
compares every picture of a smaller clip, including the reuse of a held
store after release.

The model places chroma after the coded height rounded up to 16 lines,
even with the two fixed-pitch switches. On a 318 × 174 clip, forcing 1088
lines at pitch 1920 gave 60 decodes, no frame to read and 88 memory guard
events. With 176 lines all 60 came through and each capture matched
FFmpeg's 82,998 bytes. The actual TV's plane spacing remains unverified.
Use the two returned addresses. This checks decoded samples before scaling
and color processing. It cannot establish what the physical panel shows.

#### H.264 timing and memory traffic

The [timing model](../hardware/avd-timing.h) covers the AVC and MVC
configurations of the M60-D1 stream decoder. The three streams share
one engine. A picture joins the queue when it has input, an accepted
header and a free store of the right size. There is at most one request
per stream. The worker can parse and reconstruct pixels in advance.
The guest sees the completed picture table, input space, time stamp,
stored pixels and completion events only once the job is due. Display
order can delay a frame further. A flush can still cancel a pending job.

The AV processor publishes virtual time and wakes the worker at the
next deadline. Pausing or slowing the board also pauses or slows the
decoder. A busy host can deliver a result late. It cannot finish a job
early. The worker can still serve commands, scan-out and the other
decoders while a job waits. The standalone test harness can also run
without the AV processor, using a scaled monotonic clock.

The rates let a guest run out of decoding time or memory bandwidth. An
M60-D1 with its player's clock at 4 to 8 times normal decoded 1080p H.264 with
B pictures at 90 to 105 pictures per second. The defaults give 93. How the time
divides between core and bus is an **estimate**. The model adds two costs.

* The core takes 50 µs per picture, 8 ns per elementary-stream byte
  and one second per million coded 16 × 16 blocks. Count cropped blocks
  too. A rejected picture costs only setup, parsing and input transfer.
* The video bus carries up to 4,000 MB/s (decimal). HEVC on the TV moved
  about 4,400 MB/s under the same rules, so the bus is at least that fast.
  Charge input bytes
  including PES headers and 384 bytes of 8-bit 4:2:0 output per block.
  Estimate zero, one or two frame reads for intra, P or B pictures.
  The model accounts for these reads without touching reference memory.
  At each job start, subtract the main scan's visible 4:2:0 bytes per
  raster period, or per two periods for interlaced video. A blank scan
  costs nothing. If the same wake reports a new scan and requests a
  decode, the new scan applies to that job. Halting the engine clears
  the picture and its scan charge together. Reserve at least a quarter
  of the budget for decoding to ensure progress under heavy load.

By default this budget represents the share available to video. An
optional [combined limit](BUILD.md#h264-load-tests) lets a test account
for concurrent graphics. The ARM model records two 64-bit totals outside
guest memory. The first counts GPU color and depth writes on successful
pixel jobs, including each stored sample, partial rectangles and reduced
mip levels. The second estimates 2D traffic. Count the source rectangle
once, read the destination for a blend, and write the result. A fill
needs no source read. A clipped glyph reads one mask byte per visible
pixel. A scale counts the source clamp window once, regardless of taps.

The decoder samples both totals over at least 33.33 ms of AV time and
discards old history after a gap over 100 ms or a counter reset. At
picture start it takes the lower of the video ceiling and the bandwidth
left under the combined ceiling, then subtracts scan-out. The same
quarter-budget floor applies, based on the lower configured ceiling.
Graphics can use any excess above the video ceiling without delaying
decoding. A later change affects queued pictures as they start and
leaves a running picture's deadline intact.

The combined model only slows the decoder. It omits texture fetches,
cache behavior and other DMA. It cannot predict a board reset or the
speed of software decoding on the ARM cores. MPEG-2 and MPEG-4 run at host
speed. The firmware's unverified performance words remain zero.

The **Media processors** panel shows estimates from the worker's
host-only counters. Bytes and times accumulate on completion.
Decode calls count accepted commands, including those that get an end
reply. **Frames ready** counts frames offered to the firmware in display
order. The ring reading is the unread byte count for the stream that
last completed a timed job, sampled at that completion.
Scan and graphics delays are included in bus time. Last and peak picture times cover
core and transfer time. The comparison with one nominal source frame
period also includes queue wait and omits streams without a reported
rate. A buffered player can absorb a slow picture. The maximum worker
delay past a deadline is separate. Explicit skips and pictures filtered
out by the requested type have no decode charge. Skipping a job already
in progress also counts as a cancellation.

The runs below predate that reading and used a video bus of 1,200 MB/s,
which was the default until December 27, 2026.

An offline M60-D1 guest played a five-second synthetic H.264 clip with
B pictures at 30 fps. It changed from 720p to 1080p halfway through.
Only the configured video bus rate differed between these runs.

| Video bus | Peak service | Jobs over one period | Decode calls | Completed | Frames ready | Input left |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,200 MB/s | 16.80 ms | 0 | 150 | 150 | 150 | 0 B |
| 300 MB/s | 53.83 ms | 64 | 146 | 146 | 144 | 44,368 B |

In both runs the player reported the end and the speaker capture lost
no samples. Under load the guest stopped asking for pictures while input
remained. The worker recorded no skips, rejections or cancellations.
These are guest observations. Counts can depend on the player and host.

A separate comparison replayed the same five-second clip at 850 MB/s.
Another process in the same guest cleared an offscreen GPU surface 600
times on a 60 Hz schedule. The GPU totals include the player's own draws.

| Surface | Combined limit | GPU writes | Total bus time | From graphics | Peak service | Jobs over one period |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1080p | Unset | 5,043,056,656 B | 1,102.36 ms | 0 ms | 20.73 ms | 0 of 150 |
| 720p | 850 MB/s | 2,278,256,656 B | 1,312.56 ms | 210.20 ms | 26.81 ms | 0 of 150 |
| 1080p | 850 MB/s | 5,043,056,656 B | 2,253.08 ms | 1,150.71 ms | 52.57 ms | 22 of 150 |

Core time stayed at 901.77 ms and the scan charge at 94.39 ms.
All three runs delivered all 150 pictures, emptied the ring and kept
both stereo tone pairs without losing any samples. The player absorbed
the extra delay. The overlap matters. An earlier 1080p run with the
same byte totals and combined limit but different pacing added 705.04 ms
to the bus time and put one job over a period.

Repeating the 1080p pair with the new scan applied before each decode
command gave the same 5,043,056,656 bytes of GPU writes in both runs.
Enabling the combined limit added 1,043.46 ms of graphics delay. Peak
service rose from 20.73 to 52.55 ms and 17 jobs exceeded one frame
period, up from zero. Both runs still delivered all 150 pictures and
lost no audio samples. These rates are test inputs and give no estimate
of the installed memory's speed.

The archived Cast player also played a ten-second 720p30 H.264/AAC clip
from a loopback HTTP server inside an offline guest. Each run fetched
all 2,996,301 bytes, played all ten stereo tones without sample loss and
reported the end at 10.005 s. No run triggered the guest watchdog.

| Video bus | Peak service | Jobs over one period | Decode calls | Completed | Frames ready | Input left |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,200 MB/s | 7.30 ms | 0 | 300 | 300 | 300 | 0 B |
| 140 MB/s | 45.89 ms | 179 | 287 | 287 | 285 | 109,988 B |
| 140 MB/s | 45.89 ms | 181 | 289 | 289 | 287 | 95,441 B |

That player uses the playback clock to signal the end of a track. It
can reach the final time stamp with compressed input still queued and
reordered frames still waiting. A separate test replayed the same
2,925,024 video bytes at 140 MB/s, with scan-out starting to compete
on picture 12. Stepping the clock to each deadline reproduced both
unread byte counts exactly. Continuing to request pictures brought all
300 frames out and emptied the ring after 11.95 s of virtual work.

Check **Frames ready** and **Left in ring** alongside the player's end
signal. The lower rates in both tables deliberately stress the guest.

See [changing the rates](BUILD.md#h264-load-tests), the
[model checks](../tests/sx7a_avd_timing.c) and the
[virtual clock tests](../tests/test_avd_timing.py).

#### Speed of HEVC and VP9

An M60-D1 decoded HEVC at 424 pictures per second in 1080p and 117 in 2160p.
The model holds each picture back by 0.3 ms and one second per 3.97 million
blocks of 16 × 16 pixels, which gives these two rates. Ten bits cost a quarter
more: the TV reached 94.7 in 2160p and the model has 95. VP9 is much slower. The
TV decoded two 2160p clips at 36.0 and 34.5 pictures per second, counting the
hidden pictures that only serve as references. So 2160p30 just fits and 2160p60
does not. The model takes one second per 1.15 million blocks, or 35 such
pictures per second. For 1440p that gives 78, or about 67 shown ones in a clip
with many hidden pictures, where the TV showed 63.9. These are upper limits
only. A computer that
decodes more slowly than the TV, as with 2160p60, still delivers late.

The last picture of an HEVC stream stays in the decoder until something
follows it, as on the TV. An end-of-stream or end-of-sequence unit releases it.

#### Cover of a new signal

The display firmware hides the picture after every change of its signal, also
at the start of each film. Bit 1 of `0x19560000` is clear meanwhile, which
`GetPicStatus` reports. The window shows black for that time, for HDMI 1 to 4
and for decoded video. The firmware waits for three things: a timer of
350 ms, 700 ms at 30 pictures per second or less and 200 ms more for
interlaced video, then its lock on the signal, then the start of a panel
frame. A film of 1080p60 was visible 529 and 535 ms after the display knew its
signal. The TV took 535 ms. 720p30 took about 880 ms, on the TV 805 ms.

The AV firmware hides the first five pictures after a start as well. That is
its own rule and needs no model.

#### Picture placement

[sx7a_window.py](../sim/sx7a_window.py) turns the scaler's registers into
a part of the source and a place on the panel, for HDMI 1 to 4 and for
decoded video. Offsets are on the media bus:

| Registers | Meaning |
| --- | --- |
| `0x09560250`, `0x095603a4`, `0x095603ac` | Place on the panel. The lower half of the second one is the number of columns that the scaler makes: half of the visible ones when a source up to 1,920 wide fills a panel of 3,840 columns |
| `0x0930305c` | Columns and lines that the scaler takes |
| `0x09600014`, `0x09600018` | First and last column of a source up to 1,920 wide. HDMI counts from 58, decoded video from 56 |
| `0x09560260` | First column of a wider source, plus 20. It takes two paths, and each reads 16 columns beyond the middle |
| `0x09601490` | Last line, plus 2 for progressive and 6 for interlaced HDMI up to 1080 lines. The lower half holds the width of the source, for a decoded picture of 640 columns 672 |
| `0x09303030`, `0x09303064` | Source samples per column and per line that the scaler makes as 16.16, or the inverse in a picture smaller than its source |
| `0x09303028` to `0x09303054` | Three zones of a line with a step, slope and curvature each, for the **Panoramic** picture size |

**The scaler has two banks.** The registers from `0x09303000` exist a second
time from `0x09300440`, and the second half of the picture has its own pair at
`0x09383000` and `0x09380440`. The firmware fills the bank that is not in use
and pulses bit 14 of `0x093007f0`. With the next frame the chip takes that bank
and names it in bit 31 of `0x09302ff8`. [lumo-banks.h](../hardware/lumo-banks.h)
does the same. The firmware waits up to 250 ms for the change and tries again.
While the model never changed the bank, each new signal cost it half a second,
and a film's signal was known after 0.7 s instead of 0.2 s.

The scaler takes about two more samples for its filter on a side that is cut.
They do not reach the panel, so the steps decide what is visible. 120
requests in ten HDMI formats came back within 1.7 source samples, and so did
windows for decoded video that reach beyond the panel: the firmware leaves out
that part of the source. A source with 4,096 columns is reduced to 3,840 before
the scaler.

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
  unit that the pitch is rounded up to, usually 128 bytes. The chip does not
  go below 256: on an M60-D1, rows of 1,920 pixels took 2,048 bytes, or 2,560
  with ten bits. 512 would explain these as well. Other sizes are not measured.
- **HDR10 brightness goes through the picture descriptor.** It holds the
  colors and brightness of the mastering display at `0x10c` and the content's
  own two values at `0x124`. The display firmware shapes its HDR curve with the
  greatest values of both, and takes 1,000 cd/m² for a film that names none.
- **Some ten-bit films look scrambled on purpose.** With rows of 2,560 bytes an
  M60-D1 showed 1080p60 in ten bits with the top eighth right, a zone of torn
  lines and displaced blocks below. It was clean at 30 pictures per second,
  while the clock stood, and at 60 with rows of 6,144 bytes. The AV firmware
  selects those with two switches in `AVCore_VideoSetDecMode`. The cause is not
  known. The model shows such a picture whenever more than 40 per second reach
  the screen from rows of 2,560 bytes, and the topic `memory` counts them. On
  a computer that cannot show 40 per second the picture stays clean.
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
([avd-vp9.h](../hardware/avd-vp9.h)). The real block never reads them, so the
search ends where the [memory guard](#memory-guard) closes and reports nothing. It
writes hidden frames to display memory like any others, because the
firmware shows them later without its help.

A VP9 stream that plays here can still fail on a TV. At a key frame the
stock firmware sets up three of the four saved sets of probabilities and three
of the eight reference slots. A later frame can name one of the others. This
was read in the firmware. On a TV, the first frame after one with the fourth
set was not finished in time. The model decodes all of them correctly, and the
topic [`memory`](#what-no-model-answers) counts the frames concerned.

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
a TV fits it. Before any choice the model reports no signal. A change on these
lines shows at once, because the converter's own measuring time is not known.
In one trial on a TV the first question, 2.9 s after `0x053a`, already had the
full answer for HDMI 1.

The receiver of HDMI 5 only runs while that input is chosen. With a PC at
2160p60 a TV had its first answer about a signal 2.6 and 3.8 s after the choice,
and the full one 3.4 and 4.9 s after it. The model finds the signal after 2.6 s
and leaves out the "still measuring" between the two. Bytes 1, 2 and 9 to 12 of
the answer stay 0, while a TV had other values in some of them.

The main chip's picture reaches the converter over 2, 4 or 8 lanes, by its size
and rate. The software names their number to the converter as well. If the two
differ, the converter reports no signal and loses the main chip's picture.
This hides the video and layer 1, plus the primary on the direct path. The
converter receives layer 2 independently, so a menu there remains visible.
The status line gives the requested and needed lane counts. Switching the
screen off or holding the converter in reset still hides every layer.

A stopped main raster also removes the source behind the menu, even if
the HDMI receiver remains locked. The [converter check](../tests/sx7a_frcx.c)
advances one virtual hour for each of 1080p60, 1080p120 and 2160p60.
The [panel check](../tests/desktop_check.py) verifies a translucent menu
over black, standby, restart on the menu and the return of moving HDMI.
The audio route is independent. In the [PCM check](../tests/sx7a_audio.c)
an abrupt switch produces a 3,981-count step. A synthetic guest ramps
gain in 0.25 dB steps every 0.5 ms to −48 dB before switching and restores
it after reconnect. The largest step is then 325 counts including the tone
itself, and the muted interval has 48,000 silent stereo frames. This checks
digital samples. Guest policy and physical amplifier transients remain open.

On an M60-D1 the converter found no signal for 1080p60 with eight lanes
selected instead of two. Other mismatches are assumed to act alike. With
HDMI 1 disconnected, the TV still showed Lumo's no-signal message on
December 26. The emulator reproduced this combination with eight lanes
selected and two needed. The virtual phone paired from the first capture
of the guest panel without a signal on any input.

After a change of the number (`0x050d`) the converter also has to measure the
lanes (`0x053a`). On an M60-D1 it did not report the picture before that in
three trials of two seconds each, although the main chip had it for 1.0 to 1.7 s
of them. The model does the same, and the status line and **Panel output** name the missing
measurement. The first number after a start is taken to need none, which was
not checked on a TV.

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
- For the [optical output](#optical-output) the firmware turns E-AC-3 into
  AC-3. It needs the converter's SNR offset in each frame and drops frames
  without it. FFmpeg never writes that field, so
  [make-bursts.py](../tools/make-bursts.py) adds it to the tone.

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
the same AC-3 through transmitter 6. With FFmpeg's E-AC-3 it decoded the sound
for the speakers but left its bitstream output off, on **Auto**, **Dolby D** and
**Bitstream** alike, so the socket was dark. **PCM** worked. The test tone is
the likely reason: FFmpeg's encoder leaves out the converter SNR offset
(`convsnroffste`), and without it the firmware cannot make AC-3. Lumo's base
showed the difference when it chose the way to transmitter 6 itself. Without
the offset no burst left in four guests. With it AC-3 at 640 kbit/s left, 272
of 272 bursts in 8.7 s at divisor 4. At divisor 1 on a busy PC the audio
processor fell behind with E-AC-3, and only 141 of 274 and 191 of 293 came. The
stock software has not been tried with the new tone. On a real TV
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
