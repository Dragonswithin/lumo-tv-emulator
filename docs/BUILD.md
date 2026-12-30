# Build and run

## Desktop

The reference environment is x86-64 CachyOS (Arch Linux family). The desktop uses Python
3.11 or newer with PySide6 including WebEngine, WebChannel and SVG.
Qt Multimedia is optional. Only **Play stereo test** and the guest's
**Session > TV sound** open an audio output. The automated desktop and CPU checks run without one.
The bench needs GNU Make, a C17 compiler and Linux memory files. Run as
a regular user in a desktop session. The bench has no runtime downloads.

Video playback in a stock guest also needs FFmpeg's `libavcodec` and
`libavutil` with their headers and `pkg-config`. The desktop compiles the
[video decoders](HARDWARE.md#video-decoding-and-scan-out) the first time
a guest starts and runs them without network or file access. Without them
the board starts normally, but the guest cannot open a video stream and
can hang when it tries.

```sh
make bench
python3 -B -m sim --light 512
```

`make run` starts with the light sensor disconnected. It can be attached
under **Hardware → Board** during bench operation. The input is an uncalibrated
12-bit value between 0 and 4095.

`make install` adds a launcher for this checkout in the current user's
XDG applications directory. Leave the checkout in place while using it.
`Open firmware library` is available in launchers that support desktop
actions. Dropping files on the launcher opens them for review. It does
not set a system file association or automatically start a guest.
`make uninstall` removes the matching launcher. `make clean` removes
the bench library. The web remote saves layout preferences under
`LumoTV/EmulatorPublic` in Qt's per-user settings.

### AI assistants and scripts

An AI assistant on the same PC can use the app through a local
[Model Context Protocol](https://modelcontextprotocol.io/) server. Its
client starts `desktop/lumo-tv-emulator mcp` and stops it again. The server
uses only Python's standard library, talks on standard input and output and
opens no network port. The [README](../README.md#use-it-with-an-ai-assistant)
describes the first connection.

Without further options the server joins the open window. **AI access** at
the top of the window decides what an assistant may do there. It is **Off**
until you change it. **Read only** allows the first four tools, and
**Read and control** allows all of them. The app keeps the choice for later
starts. A session that a client starts for itself does not use it.

| Tool | What it does |
| --- | --- |
| `emulator_status` | Reports the state, speed, network state, input, light, cables and USB devices. |
| `emulator_read_board` | Reads up to four board monitor topics, live or from the last boot. Picture layers, rejection counters and recent events are topics too. |
| `emulator_capture` | Returns the TV's own 1920 × 1080 picture without the window around it. `colors` adds the [picture settings](HARDWARE.md#picture-settings). |
| `emulator_wait` | Waits up to 120 seconds for standby, power on, a new picture, a still picture or an HDMI source. |
| `emulator_press_keys` | Presses up to ten remote keys, holds one key for about five TV seconds, or types text. |
| `emulator_hold_buttons` | Holds buttons on the TV itself, also together. |
| `emulator_connect` | Connects or removes cables, test patterns, HDMI-CEC devices and USB drives. Also presses Play or Standby on a CEC device, and lets a pattern ask for [HDCP](HARDWARE.md#hdcp-requests) or send [HDR10, HLG or DVI](HARDWARE.md#signal-formats). |
| `emulator_set_light` | Sets the raw level of the light sensor. |
| `emulator_power` | Switches to standby, wakes the TV or cold boots it, at another speed if you like. Also holds the ARM cores to [the TV's speed](HARDWARE.md#speed-of-the-arm-cores). |
| `emulator_save` | Saves the picture or the working card as a new file. |

The last six change something. They call the methods behind the window's
own controls, so both have the same effect. **Recent events** lists them as
"AI · …" without key names or typed text. One of them runs at a time.

- Opening firmware, choosing the network, pausing and ending the session
  have no tool. They stay with the user.
- Files go only into the folder given with `--save-folder` when the app or
  the server starts. Existing files are never replaced.
- On a card, holding **Input** for five seconds or longer needs
  `confirm_reset`, because TV firmware reads that as a setup command.
- Answers contain no guest console text, card contents, network addresses
  or device identifiers. A picture shows whatever the TV shows.

A refused command changes nothing unless its message says so. It returns
one of these codes and a sentence on what to do.

| Code | Meaning |
| --- | --- |
| `invalid_input`, `unknown_tool` | The request has a wrong or unknown value or name. |
| `not_ready` | The TV, the window or the granted access does not allow it yet. |
| `forbidden` | The user has to agree first. |
| `busy` | Another change, a dialog or a check is in the way. |
| `changed` | Another TV session is open since the last `emulator_status`. |
| `failed` | It was tried and did not work. |

While access is on, the window listens on the Unix socket
`$XDG_RUNTIME_DIR/lumo-tv-emulator/PID.sock`, which only the same user can
open. Up to four assistants can be connected. Turning access off or closing
the window disconnects them and removes the socket. If several windows allow
access, choose one with `mcp --window PID` and its process ID. With
`mcp --read-only` the server offers only the first four tools, whatever the
window allows.

Some clients stop waiting for a tool after about a minute. Raise their time
limit before you use longer waits or let an assistant save a card. A cancelled
save leaves no file.

The server can also run a TV of its own without a window. It accepts the
options for speed, network, light and a USB update of a normal start. The TV
ends with its client and discards an unsaved working card.

```sh
desktop/lumo-tv-emulator mcp --bench
desktop/lumo-tv-emulator mcp --demo
desktop/lumo-tv-emulator mcp --card path/to/card.img --save-folder path/to/results
```

Scripts can use the same commands in the open window with `call`. It prints
the answer as JSON. `--output` keeps a capture in a new file. Without a name,
`call` lists the commands and their inputs.

```sh
desktop/lumo-tv-emulator call emulator_status
desktop/lumo-tv-emulator call emulator_connect '{"port": "hdmi5", "device": "moving-pattern"}'
desktop/lumo-tv-emulator call --output picture.png emulator_capture
```

All commands are tested on the hardware bench or with stand-in processors,
and most of them have been used with running TV software. The
[roadmap](ROADMAP.md#remaining-work-in-order) lists what is left to check.

### H.264 load tests

Run `make engines` after updating this checkout. The AV processor supplies
the [decoder clock](HARDWARE.md#h264-timing-and-memory-traffic). FFmpeg
still supplies the pixels. The defaults give 1080p the speed that was
measured on an M60-D1. Lower rates test how a player copes with load. Use whole decimal numbers.

| Variable | Default | Range | Meaning |
| --- | ---: | ---: | --- |
| `LUMO_AVD_BLOCKS_S` | 1000000 | 50000 to 10000000 | Coded 16 × 16 blocks per guest second |
| `LUMO_AVD_BUS_MB_S` | 4000 | 32 to 10000 | MB per guest second shared with video scan-out |
| `LUMO_AVD_SHARED_MB_S` | unset | 32 to 10000 | Optional combined MB/s ceiling for video, GPU writes and 2D traffic |

Start a fresh process for each run. It compiles its sandboxed worker
once. No CPU rebuild is needed between settings. For example, compare
these two headless MCP sessions with the same local H.264 clip.

```sh
desktop/lumo-tv-emulator mcp --card path/to/card.img
LUMO_AVD_BUS_MB_S=300 desktop/lumo-tv-emulator mcp --card path/to/card.img
```

Read **Media processors** in the board monitor or ask
`emulator_read_board` for `{"topics":["media"]}`. Confirm **AV virtual
clock** during playback. Compare the picture times, bus time and number
over a source frame period. At 30 fps one period lasts about 33.3 ms.
If playback ends early, compare decode calls, completions, end replies,
skips, cancellations and bytes left in the ring at the last completion.
The same topic is retained for the last boot after a reset.

To isolate contention from graphics, hold the clip, overlay workload
and video rate constant. Compare one run with only
`LUMO_AVD_BUS_MB_S=850` against another with both
`LUMO_AVD_BUS_MB_S=850` and `LUMO_AVD_SHARED_MB_S=850`. Check
`emulator_read_board` with `{"topics":["gpu","media"]}` during playback.
**GPU writes** and **2D traffic** are cumulative bytes. **Graphics load**
is a recent rate, capped at the shared limit. **Added delay** counts the
part of completed pictures' bus time that the model attributes to graphics.
It remains available when the load falls to zero. A shared limit below
the video rate also reduces idle video throughput.

Check that **Decode calls** increases before comparing the two rates.
A player that decodes H.264 in software on the guest ARM cores can play
an entire movie with zero calls to the video decoder. The rate settings
do not affect that path. For software video drawn through GLES, check
**Graphics** for completed passes and rejections. An accelerated
[three-plane draw or RGBA overlay](HARDWARE.md#general-pixel-programs-and-primitives)
increments both **Rect groups** and **General shader**. Compare the same
frame with and without controls to separate them. A completed pass alone
does not tell you whether the mixer displayed the picture on time.

For a deterministic check without a card, run
`tools/check-models.sh tests/sx7a_avd_timing.c` and
`python3 -B -m unittest tests.test_avd_timing`.

## Linux hardware preview

The preview lets someone run the bench without a compiler or source
checkout. The destination PC needs x86-64 Linux with glibc, Python 3.11+
and the PySide6 components listed above. The archive has no CPU engine
binaries, TV software or settings. To run a card or the CPU demo, add
locally built engines to the same app.

### Build an archive

In a clean Git clone on the build machine, run `make preview`. The
builder reads the committed files, checks the project's source allowlist,
and compiles the bench in a private temporary directory. It writes a
`.tar.gz` and a SHA-256 file under `build/preview/`. The name includes
the short commit ID. The archive includes its full revision, matching
sources, notices and build instructions. No upload occurs.

Run `make check-preview` in a desktop session to check the archive,
install in a temporary user profile, move the extracted folder, exercise
the installed bench in a visible window and verify removal. The check
also covers existing shortcuts and modified files. Use
`desktop-file-validate` from desktop-file-utils for the optional launcher
validation.

### Install for one user

1. Place the archive and matching checksum in the same directory. Run
   `sha256sum --check <filename>.tar.gz.sha256` with the actual filename.
2. Extract the archive. Inside the extracted folder, run `./install`
   as your desktop user. Open **Lumo TV Emulator** from the app launcher.
   You can move or delete the extracted folder afterward.
3. To uninstall or replace this preview, run the command below. It leaves
   Qt preferences alone. If files were changed or added to the installation,
   the installer stops and preserves them.

```sh
"${XDG_DATA_HOME:-$HOME/.local/share}/org.lumotv.Emulator.Public/install" --remove
```

The preview and source shortcut share a launcher ID. Use `make uninstall`
in the original checkout to retire its shortcut before installing the
preview. The installer refuses to replace a different shortcut.

### Add CPU support to the same app

Check the [engine build requirements](#cpu-engines). In the extracted
preview folder, run the following commands. Keep the installed directory
free of build files.

```sh
make fetch
JOBS=4 make engines
./install --with-engines
```

This works on a first install or an existing preview of the same revision.
Reopen the app and choose **Firmware…**. An installation from a source
checkout already uses the engines from that checkout.

The installer reads four known build outputs, checks their local hashes
and records what it copied. Build the engines yourself from the matching
sources. A checksum check only detects a difference from the local manifest.
Cards, unlisted files and downloaded archives stay out of the installation.
Removing the preview also removes its verified engine copies.

For an installed CPU check from a clean checkout, run `make preview`
after building the engines. Then run `python3 -B -m tests.preview_check --cpu`.
This uses a temporary profile, moves the extracted folder, boots a synthetic
card from a folder through the installed engines and removes the test
installation. Allow 4 GB of free space in `/var/tmp` for the session.

## Tests

- `make test` checks signal routing, the sensor, remote, amplifier, contacts,
  card handling and controller uploads. No guest image is used. With FFmpeg
  installed it also plays synthetic streams through the video decoders. These
  tests need libx264, libx265 and libvpx, and skip the formats whose encoder
  is missing. With engines built from the same sources it runs the
  controller alone for two seconds with a small synthetic program.
  With PySide6 it also opens the bench on Qt's offscreen platform
  and compares the [commands for assistants](#ai-assistants-and-scripts) with
  the window's controls. No window appears on your desktop.
- `tools/check-models.sh tests/sx7a_panel.c` builds and runs one C fixture.
  Omit the filename to include all C and C++ fixtures. A C++11 compiler
  is required for the latter. Models shared by both boards run once as the
  SX7B comparison board and once with the M60-D1 profile 488 define.
- `make gpu-bench` times the M60-D1 graphics kernels and checks each
  result. The **RGBA over** and **RGBA keep alpha** rows also time the
  original triangle evaluator and compare every byte and work budget.
  This benchmark runs separately from `make check`.
- `make check-stress` lets [four bare ARM cores](../demo/sx7_stress.c) remap
  pages, rewrite code and switch address spaces at random on the built
  engine, and checks every result. Run it for a new QEMU version or a changed
  patch `hardware/sx7-*.patch`. It took two minutes on a busy 16-core
  computer, needs Clang and LLD, and is not part of `make check`. For another
  order of events use `python3 -B -m tests.stress_check --seed 2`.
- `make check` runs these Python and native checks.
- `make check-hdmi` sweeps every generated timing and color format on
  all five sockets with audio off and at each of the nine PCM settings.
  It checks signal release, routing, measured rate, chart detail, audio
  status, diagnostic sample precision and input restoration. This runs
  on the bench without a desktop, CPU build, firmware or audio device.
- `make check-uhd` tests the optional open firmware lab decoder. It needs
  FFmpeg with libx265, the libavcodec and libavutil development files,
  pkg-config and a C compiler. It generates a 3840 × 2160 HDR10 frame,
  checks metadata and 10-bit samples, rejects SDR and exercises surface
  reuse. The test does not measure the HDMI or physical panel path.
- `make check-offscreen` runs desktop, HDMI, CPU, USB, Ethernet and pause
  checks without opening windows on the work desktop. Build the CPU engines first.
  It uses Qt's offscreen platform, software rendering, temporary settings
  and only generated guest media. It does not test the desktop compositor
  or hardware acceleration. Individual Qt checks below open windows by
  default.
- `make check-ui` opens a short visible desktop test with temporary settings.
  It exercises the actual web button, input selector, sensor, key combination
  and disconnect. Leave the window in the foreground until it closes.
- After `make bench`, use `python3 -B -m tests.desktop_check --hdmi` for
  a short visible check of color sampling, cancellation and input restoration.
  Use `--library` instead to check saving a local reference and finding a moved card.

## CPU engines

This optional build targets an Arch-based x86-64 host with a merged
`/usr`, Bubblewrap, enabled user namespaces, GNU build tools, Bash,
libarchive (`bsdtar`), patch, Python, Ninja, Meson, pkg-config, GLib,
Pixman, libpng, zlib, libseccomp, Flex and Bison. The compiler, tools
and libraries must be available under `/usr`. Allow several GB of space
in `/var/tmp` during compilation.

```sh
make fetch
JOBS=4 make engines
```

Only the explicit fetch step uses curl. It gets QEMU 11.1.4 and the Arch
x86-64 dtc and libslirp 4.9.8 packages. You can instead supply the three
files under `sources/` using the [names and SHA-256
checksums](../tools/engines.sha256). The offline builder checks them,
applies the patches to QEMU and builds the ARM and MIPS programs, the
[standby controller](../native/controller.cpp) and the router of the
optional [network uplink](#network-uplink).
It checks the QEMU machine registrations and stores the programs and
their checksums under `build/engines/programs/`.

After a source update, run `make engines` in the checkout again. The
command verifies the previous binaries and checks whether the hardware
sources, patches, builder or dependency list changed. An older build
without a source record or with other programs rebuilds once. Until then,
booting a card reports that the engines need rebuilding. An unchanged build
skips compilation. Use `make rebuild-engines` after changing your compiler
or system libraries. Run `make fetch` first if an archive is missing.

The builder stages the replacement separately and uses GNU
`mv --exchange --no-copy` to swap directories on the same filesystem.
If the compiler fails or the filesystem cannot perform the exchange,
the previous build stays in place. If `build/engines` contains extra
files or local modifications, move that directory to a safe location
before rebuilding. Reopen the app to use the new engines.

### Comparison board

`make engines BOARD=sx7b` builds a second set of engines for the SX7B
comparison board under `build/engines-sx7b/programs/`. It uses the same
device models without the M60-D1 additions (profile 488), reports the
SX7B chip model to both CPUs and maps 256 MiB on the middle RAM channel.
`-M lumo-sx7,ram-layout=448` or `ram-layout=measured` selects the two
staged maps those tools also compare. The installer machine with a running
controller object restarts only the ARM cluster beside it.
It exists for research tools that compare a different stock board. The
app always runs `build/engines`. The [builder](../tools/build-engines.sh)
documents what each board selects.

### Code-entry observations

The ARM engine can report when the guest first runs chosen code pages,
for research tools that study a particular stock OS. Before QEMU starts,
set `LUMO_SX7_MARKERS` to a text file with one `M <offset> <sha256> <kind>`
line per marker and optional `T <name> <offset>` lines for the Turing
counters. See [`hardware/lumo-markers.h`](../hardware/lumo-markers.h)
for the format and the observation page layout. The project ships no
table and the app never sets the variable, so normal sessions generate
no observation code. A malformed table stops the machine.

## Firmware-free boot check

After building the CPU engines, install Clang and LLVM with ARM and MIPS
targets, `llvm-readelf` and `llvm-objcopy`. In a desktop session, use
**Firmware… → Run CPU demo** at the bench or start `make demo` directly.
Follow the instructions below the picture. The demo waits for each
button press. You can close the app at any stage.

Run `make check-boot` for the automated version. Both paths assemble
[a loader](../demo/sx7a_loader.S), [a test program](../demo/sx7a_boot.S)
and [two media programs](../demo/sx7a_boot_media.S) into a sparse
temporary card. They run the same CPU launcher and display used by
`--card`. No TV files, physical remote or network are required.

The ARM loader starts in the first twelve sectors. It initializes the
card, selects boot0 and reads the next 16 KiB over SDHCI. The guest
resumes SDMA at three 4 KiB boundaries. After checking the complete
payload it switches to user storage, increments a demo boot counter in
sector 16 and reads it back. The first boot counts as 1 and the wake
as 2. The automated check also tries damaged copies and requires the
loader to stop before any write. A separate 1,920 KiB transfer checks
479 SDMA resumes, every loaded byte, the single user block write and
the source counter. Its host read time is informational.

The generated storage test also reads 17 distinct sectors from the user
area, copies them twice with CMD25 and reads both copies with CMD18.
The SD controller first supplies 512-byte blocks, then two 256-byte
chunks per sector. The test compares the three RAM buffers and both
copies, the untouched sectors between them, the ten additional SDMA
resumes, the backend counts and the unchanged source. Only this test
build of the demo loader uses those scratch sectors.

1. Four ARM cores and both MIPS processors report in through shared RAM.
   The ARM guest starts its own C52 program. GE2D paints the background.
   A [synthetic Utgard job](../demo/sx7a_boot_gpu.S) maps GPU memory and
   draws an orange diamond from two triangles across 64 tiles. The check
   verifies both GPU completion registers, every startup pixel and the
   composition in the window. The display MIPS sets a 1080p timing,
   enables panel interrupt 35 and periodic timer interrupt 18, then
   sleeps. Its exception handler reads the panel clock and clears each
   sampled flag. The test checks [400 MHz video timestamps](STARTUP.md#video-timestamps)
   across whole output periods and checks the separate 10 ms timer
   on startup and again after wake. The AV core
   writes through all three indirect ports and reads each value
   through a different port. The test compares the readbacks and
   ready flags with the separate hardware counters.
2. The test clicks **Left** and **OK** on the web remote. The C52 uses
   Timer 0 to measure the spaces on its IR pin. It reports all 32 bits
   of each NEC frame through the mailbox. Left keeps the startup image.
   The ARM program sleeps between mixer interrupts while waiting for
   the controller. OK makes it draw a blue background on the direct
   display path. During that first primary switch it masks IRQ 116 in
   the interrupt distributor. It checks that the interrupt is pending
   and only reaches CPU 0 when the program unmasks it. The first
   recorded flip must also carry the masked distributor state and
   a C52 sample. Standby clears the live rows and retains them under
   **Board → Startup timing → Last boot**.
3. The virtual rear Input contact changes the controller's ADC reading.
   Three bars appear through the converter. The test checks the composed
   pixels.
4. Two rear Power presses put the board in standby and wake it. The
   controller keeps running while the main processors stop, volatile
   memory clears and the panel goes black. On wake the ARM program
   checks the controller's run bit, starts the media processors again
   and redraws the diamond. The test checks the external input settings
   across the cycle.
5. The test puts the TV back in standby. It simulates a rejected cold
   boot and checks that the original controller resumes with no new
   card writes. **Session → Cold boot** then starts all processors,
   including a new C52. The guest reads count 2 and writes 3, using the
   same private card. Closing the window stops the processors and
   removes the card.

On a filesystem without copy-on-write, allow the same temporary space as
for a local guest. The SmartCast wizard requires separate guest software.

To test the bench dialog, build the bench and engines. Run
`python3 -B -m tests.boot_check --demo` to verify the interactive
prompts and recovery from a missing compiler. The `--picker` variant
compresses the generated disk, checks cancellation and loads it as a
local card. It saves the changed card in standby and starts a fresh
session from it. The saved copy keeps count 1 while the new session
reads back count 2. Both variants check the transfer of HDMI settings
and the sensor value.
They also exercise the JSA1130 on the I²C bus and compare the guest's
two-byte measurements with zero, full scale and the original setting.
Rebuild older CPU engines to get the complete sensor readback.

While the diamond is visible, `--demo` also checks volume and mute.
The C52 decodes infrared frames and samples the rear volume contacts
on ADC channel 3. Each press changes the requested gain by 1 dB,
with one step per contact. At the lowest gain another step down
selects master mute. The ARM program waits for TAS5707 oscillator trim,
sets fine gain to +0.25 dB and verifies that a write without the enable
bit leaves it unchanged. It resets fine gain before enabling the outputs,
writes the controls over I²C and reads them back. The test compares
this reply with the C52 mailbox, amplifier
registers and remote meter. Changing the level while muted keeps both
channels muted. The meter scales the control value to 0–100.

The same test sends **Input** before and after **OK**, holds the rear
**Power** contact through standby, then checks two more power cycles
through the web remote. The C52 ignores early Input, samples the rear
contact once per press and keeps decoding IR in standby. Only **Power**
wakes the demo. The boot counter reaches 4 at this point. The stereo
test then connects the guest samples to a simulated output and checks
live volume, mute, pause and one more standby cycle. The boot counter
reads 5 before the cold boot check and 6 afterward. The test then steps
through the volume range by IR, checks saturation at both ends and
verifies that the C52 skips reserved amplifier codes.

Run `python3 -B -m tests.boot_check --hdmi` for a short five-input test.
The generated ARM guest first [exercises event delivery](STARTUP.md#arm-event-wakeups)
across all four cores for 256 rounds. CPU 0 posts the round number,
sends two events and waits for each peer to acknowledge that number.
The peers wait for a new round and send events back. CPU 0 also reads
each of the 28 [locks between processors](HARDWARE.md#locks-and-wake-ups-between-processors)
twice after freeing it. Only the first read may claim it. In 2,048 more
rounds CPU 1 interrupts CPU 0 while holding a lock, and at most one
release may come late. Then the guest masks the
[board timer](STARTUP.md#arm-board-timer),
waits for a pending event and stops the timer. The CPU interface must
report no eligible interrupt until unmask, then acknowledge IRQ 57
and return to idle after the clear and end of interrupt. CPU 0 also
reads the upper half of the running counter between two full reads.

The [display MIPS timer check](STARTUP.md#display-cp0-compare) keeps
input 18 pending through a higher priority Compare event. The guest
reads the priority from Cause before and after rearming Compare,
then changes the priority of input 18 and clears it. It checks 16
more Compare events with both software interrupts pending. The
six-bit priority must change as one value. During normal
operation it reads and acknowledges input 18 through the third
byte of the pending register and checks the result with a word read.
It also waits twice for a RAM word. First the ARM publishes a value
with the display interrupts masked. The third display timer interrupt
publishes a different value in the second wait. The test checks both
results and the empty word after consumption.

The AV MIPS checks its own scheduler timer, a Compare event on input 1
with a Count rate of 350 MHz. The host can stop either MIPS core at any
time. Both tests therefore repeat a step if Count has already passed the
new Compare value, or if the host interrupted the reading of two clocks.
The AV MIPS then writes one word to RAM above 1 GiB
and one to the second RAM bank through the
[fixed windows](HARDWARE.md#video-decoding-and-scan-out) of the media
cores. The test finds both words where the ARM cores expect them. ARM
CPU 0 [sends one transport packet](../demo/sx7a_boot_tsp.S) through a DMA
port of the transport processor, takes IRQ 74 and finds the payload in
the stream ring.

The generated C52 program enters IDLE with two 16-bit timers running.
Timer 1 overflows first with its interrupt masked. Timer 0 must wake
the CPU. The first resumed instruction reads a marker set by the Timer 0
handler. The test checks that marker, the pending Timer 1 flag and
the two timer counts. The handler stops the timers one cycle apart.
Both must include the cycle that the C52 spends entering the handler.

The guest C52 then copies a synthetic EDID into four DDC banks and raises the
hot-plug pins. The display MIPS selects a powered socket and handles
capture interrupt 33. The test reads the guest's timing measurements,
video and audio packets, and PCM clock counters. The elapsed capture
ticks must agree with the source rate, including fractional rates and
interlaced fields. The test also checks a 5 V
plug with no picture and loss of each signal on unplug. On HDMI 5 the
ARM guest uses I²C to program the converter and read its timing and
audio status. The test retunes HDMI 5 from 1080p120 to 2160p60, verifies
that amplifier settings and write counts stay stable across the retune,
then checks the controls again while the sensor and converter share the
bus. It selects HDMI 1 while both are connected, drops the clock with
the cable still powered and checks recovery. It verifies the native
chart and window pixels. HDMI 1 and HDMI 5 each cycle through all nine
PCM settings. HDMI 5 always uses a 16-bit diagnostic loop at the rate
reported by the converter. The test silences and unplugs that source
while HDMI 1 stays locked, then checks the switch back to HDMI 1.
While HDMI 5 is chosen, the synthetic HDMI card also uses Menu to draw a black
overlay, Info to clear the same pixels and Exit to hide the overlay without
erasing it. The page covers HDMI 1 and never HDMI 5, whose picture does not
pass the main chip. A fresh viewer must recognize the closed secondary plane
even after missing the initial show and hide. The test checks a return
through HDMI 1 with an unchanged address and flip count. It checks the
first valid EDID on all five ports and compares EDID, lock, read and
route times on both clocks for HDMI 1 and 5. These key actions are
specific to the test.
With the closed overlay still holding opaque black, the test switches
to **Moving pattern**, waits for two distinct pictures on the same
lock and then checks the original static chart. The separate desktop
check compares complete moving frames with the converter raster and
keeps the pan position in the 1∶1 view during a picture update.
The [bench tests](../tests/test_board.py) reconstruct each supported
raster size from one full image and the changing band of rows. After
skipping pictures and restoring the static image, the reconstructed
buffer must match a fresh read of the entire raster.

On the main receiver the display processor marks each fresh capture
after signal loss so the ARM can reveal a relocked input even when it
missed the loss. The test cycles clock loss and recovery three times.
During the direct display switch it checks HDMI 1 timing at both
ends of the first IRQ 116 mask and on every intervening pulse.
It compares every AV sample with the bench generator,
checks the mailbox interrupt, verifies frame counts against timer
acknowledgments and waits for format release after unplugging. For
an audible check see [Stereo test](HARDWARE.md#stereo-test).

The HDMI check switches between generated 800 × 600, 1024 × 768,
640 × 480, 720 × 480, widescreen 576p50, 2160p60, 1080p120 and 1080p24.
The MIPS guest selects fixed output totals from the incoming AVI video
code, and for 2160p60 and 1080p120 another panel clock. The
first two PC inputs both have code zero, so it distinguishes them by
their measured horizontal and vertical totals. The 640 and 720 pixel
wide inputs both round to 59.94 Hz. At 25.175 and 27 MHz the test
expects 2,343 whole processor lines per input period and 1,122 panel lines
per processor frame. Both use 2,344 processor and 1,122 panel lines for
output. The 576p test uses 2,809 and 1,345.
The display guest handles processor A interrupt 27, compares its output
timestamp to the panel input and records the two upstream line counts.
The test checks the guest timestamps for each pair of rasters.
At 24 Hz it compares the processor and panel intervals with 309 MHz
divided by 2,200 × 5,852 and 148.5 MHz divided by 2,208 × 1,401,
respectively. It counts both [mixer interrupts](STARTUP.md#mixer-interrupt-rates)
at 120 Hz, during the film and again after the **Info** key gave the menu
layer its own raster of 59.947 Hz. It keeps HDMI 1 locked at 24 Hz while selecting a 50 Hz
source on HDMI 5. That picture [joins behind both rasters](STARTUP.md#hdmi-5-and-the-background-receiver),
and this guest leaves them alone, so the 48 Hz output and both line counts
must not change. This exercises the
[two programmed rasters](STARTUP.md#display-processor-and-panel-clocks)
without a stock image. The rates that the stock display program reaches with
interlaced, faster or missing inputs are in the
[model test](../tests/sx7a_follow.c).

## Local guest

Use only a trusted, nonpersonal image you are entitled to run. The CPU
launcher expects 3,964,141,568 uncompressed bytes
in the virtual eMMC layout, in order of boot area 0 (2 MiB), boot area 1
(2 MiB), RPMB space (512 KiB) and user area (3,866,624 KiB).
The [model registry](../sim/profile.py) defines this order and size for
the M60-D1. The selected model also identifies the board backend, USB
sockets and update format. Each new model requires working device and
boot support in addition to its registry entry.

Choose a raw card, a gzip copy of one card, a folder of card regions
or a ZIP containing a full card. ZIP members can be stored or deflated.
The launcher streams the card into the disposable session file and
checks the expanded size and archive checksum before booting.
It never extracts an archive tree.

`python3 -B -m sim --model M60-D1 --check-firmware PATH` is a quick
layout check. It reads headers and a small update selector if present.
It also identifies a UTV file or a ZIP containing one UTV update.
A retail update requires an already bootable, compatible base card.
The selected TV determines the expected layout. No filename or size
check can prove that a particular build belongs to that TV or will run.

### A card in separate files

If your image is split by storage region, drop the folder on the bench
or choose **Base card → Browse → Folder of card regions…**. The same
folder works with `--card` and `--check-firmware`. You can also put
the regions in one ZIP and select **Card file…**. The M60-D1 accepts either
column of names below. The files may also have a `.bin`, `.img` or `.raw`
extension. Use a consistent device number for Linux names.

| Region name | Linux name | Expected bytes |
| --- | --- | ---: |
| `boot0` | `mmcblk0boot0` | 2,097,152 |
| `boot1` | `mmcblk0boot1` | 2,097,152 |
| `rpmb` | `mmcblk0rpmb` | 524,288 |
| `user` | `mmcblk0` | 3,959,422,976 |

Keep the four files together in one folder. The importer reads the
regions in model order and checks each size. For a local folder, choose
the directory directly containing the four regular files. The importer
skips unrelated names, rejects links to regions and never searches
subfolders. Use a folder with at most 512 entries. Keep any USB update
in a separate file.

After building the engines, run `python3 -B -m tests.boot_check --folder`
to try a generated card folder. Use `--library` for a ZIP of the same
regions and a synthetic update.

### USB updates

Run a disposable copy of a known compatible card with the update on
the first virtual USB port. For example, from the source checkout run

```sh
python3 -B -m sim --model M60-D1 --card base.img.gz --update release.zip
```

The ZIP may contain one UTV file and its matching `updatelogic.txt`.
The emulator preserves both files, including an empty selector. When
given a bare `.utv` or an archive without a selector, it uses the
filename as the selector. Keep the original filename. The update limit
is 1 GiB. Use a trusted package intended for your exact TV.

Under **Hardware → Ports**, disconnect the drive and select **Firmware update**
again if the guest expects insertion after startup. Only one socket
can hold that drive at a time. Each socket also offers an independent
**Sample drive** with a generated color chart and text. **Hardware →
Board → Storage** distinguishes backend totals from completed reads of
the MBR, root directory and file ranges for the current insertion.
The [counter definitions](HARDWARE.md#reading-the-bench) explain rereads
and partial coverage. USB 1 is the modeled EHCI0 socket and USB 2 uses
xHCI. The physical socket order is provisional.

The guest sees a read-only FAT32 disk. The TV software decides whether
to recognize and install an update. The emulator cannot confirm a
successful installation from insertion or read counters. The temporary
card and USB selection survive virtual standby. Closing the guest
discards unsaved changes. No physical drive or TV is involved.
Use `python3 -B -m tests.boot_check --usb` to exercise both ports with
a synthetic package, including rapid swaps and standby. Only this test
build includes the [USB reader](../demo/sx7a_boot_usb.S). It checks
the bytes returned to the guest against the synthetic file markers,
then independently checks the per-port counters. The initial boot reads
the update drive on EHCI0. After a swap, wake and cold boot read the
sample drive on EHCI0 and the update drive on the USB 2 root of xHCI.
With `--usb --pause` the cold boot checks xHCI with EHCI0 disconnected.
Each check uses seven READ commands totaling 10,240 bytes per drive.
The guest repeats one sector and then fills a seven-sector gap. This
checks that the distinct byte counts ignore both rereads and padding.
This tests the two modeled controllers at high speed. It does not
establish SuperSpeed operation or physical connector order.

On each boot the same guest configures the internal radio on EHCI1 and
reads its device descriptor and full configuration through the controller.
The check compares Bluetooth, voice alternate settings and Wi-Fi
endpoints with the modeled device and reads the [seven HCI replies](HARDWARE.md#measured-hci-answers)
over USB. It keeps the uplink off.

### Virtual Logi Bolt receiver

Run the [Linux input check](../tools/bolt_guest.py) in a disposable ARM
guest with the same installed, isolated rig as [the panel checks](SIDEWAYS.md).
It uses the kit's local tree and requires no release package.

```sh
~/AIControl/scripts/project_step.py nice -n 14 tools/check-sideways.sh --bolt
```

The xHCI USB 2 socket must be free. Create one `sim.bolt.Bolt(board)` per
guest on the host. After `bolt.plug()`, wait for `bolt.status()["configured"]`
and for Linux to open its input handlers. These are ordinary USB interrupt
reports. The three independent queues each hold 256 reports. An unopened
handler can leave reports pending on its own endpoint. `bolt.flush()` waits
for all three to drain.

```python
bolt.press("a")
bolt.type("Hello!\n")               # US ASCII, up to 128 characters per call
bolt.hold(0xe0)                    # left Control
bolt.press("c")
bolt.release()                     # or release one key by character or usage
bolt.move(300, -257, buttons=24)   # two side buttons
bolt.move(0, 0, buttons=0)
bolt.scroll(60)                    # half a detent
bolt.scroll(60)
bolt.consumer(0xcd)                # Play/Pause
bolt.hold("a")
bolt.flush()
bolt.unplug()                      # no synthetic key-up
bolt.plug()                        # starts neutral
```

The receiver uses the reported 046d:c548 identity, 12 Mb/s and 98 mA.
The guest's own usbhid binds four interfaces. Its keyboard and mouse
appeared as event0 and event1/mouse0, with consumer keys on event2.
The [original descriptors](../hardware/lumo-bolt-reports.h) give the
fourth interface a lab feature byte. Linux exposed four hidraw nodes in
this guest, one more than reported on the TV. The guest left the wheel
multiplier off. In that mode the host accumulates 1/120-detent steps
until a whole detent is available. A driver enabling the multiplier
receives the fine steps directly. `bolt.scroll(n, raw=True)` sends the
signed wheel field verbatim. There is no receiver firmware or wireless
pairing protocol.

### Offline LE accessories

Build the M60 CPU engines and bench, then run this from the emulator checkout.
It uses the sibling Lumo TV project's `home/hid_lab.py` and locked Bumble
dependencies under `sources/phone`. Set `LUMO_TV` or `LUMO_SOURCES` to
override those roots. The ordinary emulator needs neither dependency.

```sh
~/AIControl/scripts/project_step.py nice -n 12 tools/check-le.sh
```

The [headless test](../tests/le_guest.py) runs a Bluetooth host in Python.
The [test ARM program](../demo/sx7a_boot_usb.S) carries all of its commands,
events and ACL packets through EHCI1. A normal Lumo card supplies its own
Bluetooth host. No host Bluetooth device, internet uplink or real phone
participates. The test checks four simultaneous HID links alongside the
discovery phone, battery changes, both pairing modes, sleep, a lost key
press, resubscription and an incomplete HID report map.

For an offline Lumo guest, use those same Python paths, import
`Radio` from `sim.le_radio` and pass `radio=Radio()` to `sim.machine.Machine`.
Keep the radio object for the test. The first four devices below advertise
by default. Pass a tuple of names to select any subset. Use
`Radio(secure=False)` to exercise legacy pairing. The controller uses
Bumble's LocalLink and keeps bonds in memory for one ARM boot.

| Name | Input sent by `radio.press(name)` |
| --- | --- |
| `keyboard` | Left Shift and A |
| `mouse` | Left button, motion +12 and −7, wheel −1 |
| `gamepad` | Four axes, two triggers, hat and button 1 |
| `remote` | Consumer Play/Pause, usage `00cd` |
| `broken` | Keyboard data with a report map truncated during its Report ID |
| `phone` | Discovery only, no HID or application data |

Wait for `radio.status(name)["subscribed"]` before pressing or releasing.
Report Reference is `01 01`. The value itself omits the ID.
`radio.release(name)` sends the neutral report. Use
`radio.set_battery(name, 17)` to change the percentage. Sleep with
`radio.withdraw(name)` and wake with `radio.advertise(name)`.
`radio.withdraw(name, lost=True)` ends the link without sending key-up.
The guest must clear its held inputs on disconnect. Reconnect starts
neutral and requires a fresh subscription.

Wrap each test after USB enumeration in
`with sim.network.unchanged_usb(board.wifi):` to fail on any whole-device
reset, even if Wi-Fi immediately rejoins. `sim.network.usb_resets(board.wifi)`
reads the current count. HCI Reset and USB reset both discard
pending HCI packets from the previous generation.

### MX and Xbox LE fixtures

Use the same dependencies. This [ARM USB trial](../tests/devices_guest.py)
keeps the phone connected alongside the keyboard, mouse and both controller
variants. It exercises only LE.

```sh
~/AIControl/scripts/project_step.py nice -n 15 tools/check-le.sh --devices
```

For the three-device setup use
`Radio(("mx-keyboard", "mx-mouse", "xbox", "phone"))`. The Device
Information service reports USB-IF PnP IDs with unknown version zero.
All reports are synthetic. The controller firmware and the real report
map are unknown.

| Name | Bluetooth PnP ID | Behavior |
| --- | --- | --- |
| `mx-keyboard` | 046d:b366 | MX Mechanical with passkey entry |
| `mx-mouse` | 046d:b034 | MX Master 3S with Just Works |
| `xbox` | 045e:0b13 | Model 1914 style, retains its bond across absence |
| `xbox-old-bond` | 045e:0b13 | Reordered fields and one lost controller bond |

When `radio.status("mx-keyboard")["waiting_for_passkey"]` becomes true,
send the guest's displayed six digits as a string with
`radio.enter_passkey(digits)`. Each MX device takes a new resolvable
private address on the next advertising session. Both keep their original
identity. The test checks encrypted reconnection without another prompt.

After subscription, try
`radio.xbox_input("xbox", sticks=(111,65432,432,50123), triggers=(231,910), buttons=0x4001, hat=6, share=True)`.
Stick values are LX, LY, RX, RY in 0…65535. Left and right triggers
run from 0 to 1023. Bits 0…14 are Button usages 1…15. Hat zero means
neutral, then 1…8 clockwise from up. Share uses Consumer Record in these
maps. The [test reader](../tests/test_le_gamepad.py) interprets the
field positions from the received HID report map. Both layouts have the
same byte count. The test also checks battery reads and notifications.

To reproduce a [rejected pairing](https://atar-axis.github.io/xpadneo/#gamepad-does-not-connect-at-all-runs-a-reconnect-loop-or-immediately-disconnects),
pair the old-bond variant, call `radio.withdraw("xbox-old-bond")` and
then `radio.advertise("xbox-old-bond")`. Only the virtual controller
loses its bond. The [test central](../sim/le_reconnect.py) keeps the
guest bond until explicit removal. It stops on the first missing-key
response, shows one sentence ending in “Remove and pair again” and
checks that a fresh pairing works. Its limit of three reconnect attempts
in any 60 seconds is a lab choice. A simulated clock covers a week away
within one boot. The guest application still has to implement and test
its own messages, policy and persistent storage. Use `Audit` to count
attempts from an external host, including failures before connection.
`peak_links_per_minute` counts established links including manual pairing.

### Offline Classic accessories

Use the same dependencies as the LE test, plus FFmpeg with SBC. This
runs the LE checks and then the [Classic ARM guest](../tests/classic_guest.py).

```sh
~/AIControl/scripts/project_step.py nice -n 12 tools/check-le.sh --classic
```

For a guest with the LE phone and all three Classic peers, pass
`radio=Radio(("phone",), classic=("keyboard", "pad", "headphones"))`.
Select Classic devices independently of the LE list. Discover them by
inquiry, connect, authenticate with Secure Simple Pairing and enable
link encryption. Use `radio.classic_discoverable(name, False)` to hide
one from inquiry. Pass `True` to make it visible again. The lab keeps
the bonds only in memory.

After the guest opens both HID channels, wait for
`radio.classic_status(name)["ready"]`. Send complete input reports with
`radio.classic_input("keyboard", keys=(4,), modifiers=2)` or
`radio.classic_input("pad", left=(0, 255), right=(32, 100), dpad=3, buttons=2)`.
Use the same call with the name alone to release. The keyboard takes up
to six usages. The pad has two 8-bit sticks centered at 128, a clockwise
hat from 0 (up) through 7 with 8 neutral, and 14 buttons beginning with
square, cross, circle and triangle. Its generic HID descriptor omits
vendor-specific functions.

The headphones offer one SBC sink at 44.1 or 48 kHz.
`radio.classic_status("headphones")` includes streaming state, rate,
packet, frame, sample and byte counts, gaps and errors. The test sends
30 generated frames over three RTP packets and exercises ACL fragmentation
across the 1,021-byte boundary. It checks both packet pools and rejects
unsupported commands 202d and 202e through guest USB.
An independent LocalLink test compares the received SBC and decoded PCM
byte for byte. The sink accepts complete SBC frames per RTP packet.
It neither plays audio nor models speaker latency or RF loss.

### Starting a card

Open `make run` and choose **Firmware…**. The library works even before
building the CPU engines. Until the engines are available, **CPU setup…**
shows the build commands for this copy of the app. It runs nothing.
Drop a local file or a pair of files on the
bench or in the dialog. A full card and a USB update go in separate
fields. Check the selected model and guest speed before booting.

**Remember…** saves a label and absolute path under the current user's
configuration directory in `LumoTV/firmware/`, separately for each TV
model. Select a saved entry to access **Manage**. You can rename it,
locate a moved file or folder while keeping the same label, or forget
the reference. Opening a file once does not add it to the
library. Files are checked again at boot. Keep source files private.

With the engines built, select **Boot card** or **Boot with USB**.
The dialog starts at normal speed. On a slower or busy computer choose half
speed. The connected cables, source timings,
audio modes and light sensor carry over by default. Clear the checkbox
to boot without them. Cancelling or choosing an invalid image leaves
the bench available. A successful boot replaces the bench in the app.

The command line also accepts a local card.

```sh
python3 -B -m sim --firmware
python3 -B -m sim --firmware /path/to/board.img /path/to/update.zip
python3 -B -m sim --card /path/to/board.raw
python3 -B -m sim --card /path/to/board.img.gz --clock-divisor 2
```

`--firmware` opens the library for review, with zero, one or two files.
`--card` starts a working copy immediately.

If the emulated controller cuts power before startup completes, try
`--clock-divisor 4`. The CLI default is 1. Options 2, 4, 6, 8 and 16 allow
more host time per guest second. The ARM, both MIPS processors, controller
and remote share the setting. A six-second hold at divisor 4 takes about
24 seconds on an unloaded host. A slow host can take longer as
the [main processors follow the controller](STARTUP.md#keeping-the-processors-together).
The controller still decides when to cut power.
The clock setting cannot fix a missing board configuration or service.
Under **Hardware → Board → Startup timing**, select **Last boot** to
see if the C52 asserted reset after a 40-second request and before any
25-second request. Compare [Peak lag and Board delay](HARDWARE.md#reading-the-bench)
to distinguish the worst stall from the cumulative delay. Slower guest speeds
can help when host CPU time is limited. Opening the same original
card again uses a fresh working copy.
**Cold boot** in standby retains earlier writes on the current copy.

After all processors start and button presses finish, choose **Session →
Pause** to hold the current frame. The emulator stops the ARM cores,
both MIPS processors and the C52 clock. The hardware monitor stays
available. **Session → Resume** continues the current guest.
The temporary card remains in use while paused. For a persistent
copy use [standby and Save card](#keep-a-changed-card).

Run `python3 -B -m tests.boot_check --usb --pause` for a short check
of the processor states, clock timing, USB connections and shutdown
while paused.

Allow 4 GB free under `/var/tmp` for the disposable card plus sufficient RAM
for a 2,560 MiB guest and the host processes. The original is opened
read-only, copied to a private temporary file and closed before launching
the processors. An initial copy can take time before the window appears.
Each engine runs inside a separate Bubblewrap namespace. No host networking,
radio, physical input device or shared host directory is connected to the
guest unless you choose a [network uplink](#network-uplink). Guest consoles
are discarded. Use a dedicated test machine for untrusted software.

### Network uplink

For an offline test of the Ethernet controller, build the engines and run
`python3 -B -m tests.ethernet_check`. A generated ARM program uses the
MAC and PHY registers, DMA descriptors and IRQ 61. The test exchanges
two fixed non-IP frames through private memory queues. It opens no
window and starts no router. This check also runs in `make check-offscreen`.

Every session starts **Offline**. The guest's Ethernet and Wi-Fi adapters
are present but have no upstream. To give a booted card internet access
through this PC for one session, choose **Ethernet**, **Wi-Fi** or
**Ethernet + Wi-Fi** under **Network** in the firmware dialog, or pass
`--network ethernet|wifi|both` with `--card`. The choice is never saved.
The demo and the hardware bench are always offline.

Each enabled adapter gets its own `lumo-router` process with a separate
libslirp NAT, DHCP lease and DNS forwarder (Ethernet `10.0.2.0/24`, Wi-Fi
`10.0.3.0/24`, guest address `.15`). The router runs in its own Bubblewrap
namespace that shares only the host network and `/etc/resolv.conf`. It
forwards ARP, DHCP, DNS and TCP, UDP or ping requests to public IPv4
addresses. It drops traffic to private, loopback, link-local, shared and
documentation ranges, including your LAN and this PC. There is no inbound
forwarding, tap or bridge. Routers restart with each main-board power-on and stop in standby.
**Board → Network** shows each link's state and counters, never addresses
or packet contents.

Stock TV software may contact its maker's servers, including advertising
and viewing-data services, once online. Use only trusted, nonpersonal test
images and keep sessions offline unless you need the network.

The public launcher is experimental. Release of a processor confirms only
that the corresponding launch event occurred. It does not establish that an
OS, wizard, application or service works. **Session → End session** returns to
the hardware bench when available. Closing the window quits the app.
Both discard the working copy. To test the library with a synthetic
ZIP card and update, run `python3 -B -m tests.boot_check --library`.

### Restart from the working card

Wait for updates and writes to finish, then press **Power** and wait
for **Standby**. Pressing Power again wakes the existing C52. To
simulate disconnecting and restoring mains power, release all buttons
and choose **Session → Cold boot**. This replaces the C52 as well as
the main processors. The session keeps its private eMMC, speed, HDMI
settings, sensor and USB connections. Disconnect an update drive first
if the next boot should run without it.

To change the speed, use **Session → Cold boot at another speed** in
standby. Choosing a rate starts the new boot immediately. The change
applies to all processors and the infrared transmitter. A later wake
uses that rate too. **Hardware → Board → Last boot** still shows the
earlier speed and the readings taken before the reset. The **Scaled
host** counter continues across boots. **Recent events** starts a new
C52 clock on each cold boot. A wake from standby keeps the same C52
clock.

### Run programs at the TV's speed

Programs run faster here than on a TV. To judge how smooth something will be
there, check **Session → ARM cores at the TV's speed**. It takes effect at once
and lasts until you clear it. The command line has `--cores tv` for `--card`
and `--demo`. **Hardware → Board → ARM cores** shows how much of the work this
computer ran slower than the TV would. If that is more than a few percent,
combine it with a [slower clock](#local-guest), which gives this computer
more time for the same work. The speed is an estimate, see
[Speed of the ARM cores](HARDWARE.md#speed-of-the-arm-cores).

### Keep a changed card

Once the guest finishes writing and any updates or restarts have
completed, use **Power** to put the TV in standby. Wait for **Standby**
and select **Session → Save card…**. If the screen goes dark but the main processors
are still running, the button stays unavailable.

Choose a new name on a local filesystem that supports hard links.
Use `.img` for a full raw card or `.img.gz` for a compressed copy.
The file appears only after the copy completes. Existing files are
never replaced. The copy contains the whole TV storage, including any
settings or personal data. Keep it private.

Choose **Remember…** in the confirmation to add the new card to this
model's library. Closing the confirmation leaves the copy on disk without
creating a reference. Open that file as a **Base card** in a new session. It starts from power
on. RAM, USB attachments and processor state are excluded. Saving a card
cannot verify that the guest installed an update successfully. The
**Remember…** button inside the firmware library just stores a filename
and label. Use **Session → Save card…** in standby to preserve guest writes.
