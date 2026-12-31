# Lumo TV Emulator

[Project page](https://lumotv.org/emulator/) · [Build guide](docs/BUILD.md) · [Hardware coverage](docs/HARDWARE.md) · [Roadmap](docs/ROADMAP.md)

Lumo TV Emulator is an open-source TV hardware emulator for Linux.
Try virtual inputs, use an infrared remote and run your own compatible
firmware without connecting a physical television.

We're building one app for TVs from different manufacturers. Each model
has a hardware profile that describes its board, storage and connections.
The [firmware library](#bring-your-own-firmware) keeps your files organized
by model, so you can try different releases on the same virtual TV.

![The virtual TV showing a generated test chart, with its rear buttons and the virtual infrared remote](docs/hardware-bench.png)

## The desktop and Lumo's own screens

The [desktop study](study/README.md) builds the optional desktop of
[Lumo TV](https://github.com/Dragonswithin/lumo-tv) and runs it in a plain
ARM guest on the PC, beside Lumo's own app screen. That guest is not the
emulated M60-D1. It has files, a text editor, pictures, a terminal and a
browser, and keeps its own made-up sample data.

![Lumo Hub in the ARM guest with apps and inputs](study/visit/1-hub.png)

![The desktop in the ARM guest with sample files, a text editor and the Start menu](study/visit/menu.png)

![The desktop browser showing a made-up page](docs/desktop-browser.png)

## What a result here doesn't prove

A pass says how the program behaved on a virtual board or in a guest on your
PC. It doesn't show how the real panel, HDMI ports, sound, radios or chips
behave, how fast anything is on the TV, how much memory is left there, or
that installing or recovering on a physical TV is safe.

## Supported TVs

| Manufacturer | Model | Board | Status |
| --- | --- | --- | --- |
| VIZIO | M60-D1 | SX7A 488 | Hardware bench and CPU demo available. [Firmware boot is experimental](docs/HARDWARE.md#local-boot-observations). |

This is the first supported TV. More brands and models are planned.
See [adding a TV model](docs/HARDWARE.md#adding-a-tv-model) for how to
contribute hardware support.

## Try it without firmware

On x86-64 Linux with GNU Make, a C17 compiler, Python 3.11+ and PySide6
including Qt WebEngine, WebChannel and SVG, run

```sh
git clone https://github.com/Dragonswithin/lumo-tv-emulator.git
cd lumo-tv-emulator
make run
```

**Hardware bench** opens on HDMI 1 with a locally generated 1080p60 SDR chart.
An in-process driver exercises the emulator's device models. This mode has
no guest OS, setup wizard or TV apps.

1. Open **Hardware → Ports** and select **HDMI 5**. Choose **Test pattern** and then
   **Select HDMI 5**. The remote sends a virtual infrared frame.
2. Change the resolution, refresh rate or color sampling. Try **Moving
   pattern** to follow a target with one black mark per port number.
   Use **1∶1** and drag the chart to inspect fine detail. Unplug the
   source with **Disconnected**.
3. Under **Hardware → Board**, attach the light sensor and compare the
   slider with the raw sample. Hold two rear buttons to inspect their
   voltages as ADC counts.
4. Under **Hardware → Checks**, choose an HDMI input and run **Quick check**.
   Select a result to see its measured rate, color detail and EDID status.
   The bench restores your input when the check ends or you press **Stop check**.
   A pass applies to the [virtual signal path](docs/HARDWARE.md#hdmi-checks).

For an optional [stereo test](docs/HARDWARE.md#stereo-test), select a
test pattern on any HDMI port, choose an **Audio** format and select that
input. **Play stereo test** plays three seconds on your computer's
default output, first left, then right, then both. This uses PySide6
Qt Multimedia. HDMI 5 reports only the rate, so its test uses 16-bit
samples. **Hardware → Board → Amplifier** shows gain, mute and shutdown
settings. The emulator stays silent until you press Play or turn on
**Session → TV sound**, which plays what the guest sends to its speakers.
With a card, **Optical out** under **Hardware → Ports** shows the TV's
[digital sound](docs/HARDWARE.md#optical-output) and can record it.

**Hardware** and **Remote** can be open together. In a narrow window
these buttons switch between panels, keeping the display in view.

Use `make install` for a per-user launcher pointing to this checkout.
`make uninstall` removes that shortcut.

To build a **Linux hardware preview** with a standalone per-user install,
run `make preview` in a clean checkout. The archive includes the bench
and its source. It requires Python and PySide6 on the destination PC.
You can add locally built CPU engines to the same installation with
`./install --with-engines`.
See [preview installation and checks](docs/BUILD.md#linux-hardware-preview).

## Bring your own firmware

1. Select your TV and open **Firmware…**. Drop your card on the bench
   or browse for it. **Remember…** saves a name and path on your PC.
2. Choose a complete card as your **Base card**. The first model takes
   a raw, gzip or ZIP image, or [separate regions in a folder or ZIP](docs/BUILD.md#a-card-in-separate-files).
   You can try any release built for that hardware.
3. For a retail update, add the ZIP or UTV as a **USB update** alongside
   the compatible base card. The guest decides whether to install it.
4. With the [CPU engines](docs/BUILD.md#cpu-engines) installed, choose
   **Boot card** or **Boot with USB**. To keep changes, wait until all
   updates finish, put the TV in standby and choose **Session → Save card…**.
   Use the new file as your next base card. **Session → End session** discards the
   working copy and returns to the bench.

To restart every processor using the current card, put the virtual TV
in standby and choose **Session → Cold boot**. If startup ended early,
try **Session → Cold boot at another speed** and choose a slower setting.
Both options keep the working copy and connected devices in place.
**Session → ARM cores at the TV's speed** slows programs down to about the
speed of a real TV, to judge how smooth they are there. Use
**Save card…** separately to keep changes after closing the app.

After standby, use **Hardware → Board → Last boot** to compare the last
readings with the running TV. **Panel output** shows the graphics pages,
HDMI path and any solid color covering the input. **Standby controller**
shows whether the C52 clock and button sampling continue after the
main processors stop. **Startup timing** puts the first graphics frames,
valid HDMI profiles, signal lock, timing read and panel route alongside
the controller's watchdog requests. **Peak lag** shows the worst
single delay. **Board delay** totals the time the emulator
[slowed the board to keep the clocks together](docs/STARTUP.md#keeping-the-processors-together).
If a reset follows the
40-second request before any 25-second requests, compare
[a fresh copy at quarter speed](docs/STARTUP.md#limited-host-cpu-time).

To identify a file without starting the TV, use

```sh
python3 -B -m sim --model M60-D1 --check-firmware path/to/firmware.zip
```

See the [firmware guide](docs/BUILD.md#local-guest) for the layout,
the difference between a card and an update, and what gets checked.

## CPU emulation

The first hardware profile combines four ARM Cortex-A9 cores and two MIPS media
processors in QEMU with a program of its own for the C52 standby controller.
It can attempt a cold boot from a compatible card you have the right to use.
The original file stays read-only. Closing the app discards the working copy.

After [building the engines](docs/BUILD.md#cpu-engines), choose
**Firmware…** on the bench. You can select the guest speed and keep
your current virtual connections.

- **Run CPU demo** boots an [original program](demo/) without a TV
  image. With Clang and LLVM installed you can also run `make demo`.
  While the orange diamond is visible, connect a test pattern and
  select any HDMI input to display it behind the diamond. Try the
  remote or rear volume keys and **Mute**. The meter follows the
  virtual amplifier controls. You can also run the stereo test while
  the diamond is visible. Press **OK** for
  a blue background, then **Input** below the screen or **Current
  input → TV input list** on the remote for three color bars.
  **Power** works on any screen, from the remote or the TV buttons.
  Press once for standby and again to wake.
- **Boot card** starts a disposable copy of your own compatible full
  card. You can cancel while the working copy is being prepared.

`make check-boot` checks the demo automatically, including the eMMC
loader, all four ARM cores, both media processors, the C52, infrared
decoding, a GPU shader draw and a standby and wake cycle. **Hardware →
Board → Storage** shows card transfers and USB reads. Run `make engines`
again to update an older build.

**Hardware → Board → Media processors** shows H.264 decode requests,
frames ready, estimated timing and video memory traffic. **Graphics**
shows GPU writes and estimated 2D transfers. For a player that falls
behind, [test with less bandwidth or a shared limit](docs/BUILD.md#h264-load-tests)
and compare the input left in the decoder ring.
For GPU composition, see the [M60-D1 buffer sharing checks](docs/HARDWARE.md#sharing-finished-graphics-on-the-m60-d1)
and the [720p and 1080p overlay layouts](docs/HARDWARE.md#comparing-hdmi-5-layers).

To keep the emulator off your desktop during testing, run
`make check-offscreen` after building the engines. It exercises the
desktop controls and generated guest, including HDMI, USB, memory-only
Ethernet and standby.

**Experimental.** A stock M60-D1 card runs from a fresh installation
through setup to SmartCast Home and its [everyday features](docs/STARTUP.md#stock-features):
settings, apps, HDMI inputs, USB files and unprotected live channels. A
16-core computer runs Home at normal speed. The card needs a few documented
[file changes](docs/STARTUP.md#guest-file-changes).
Protected playback and Netflix [cannot be emulated](docs/STARTUP.md#not-emulated).
Without the changes, a fresh installation waits for a
[certificate](docs/HARDWARE.md#local-api-certificate-not-emulated) that only
the factory can issue.

The project includes no TV firmware, provisioned device identity, keys,
accounts, certificates or online services. Guest networking stays isolated
unless you choose an optional [network uplink](docs/BUILD.md#network-uplink)
for a session. Use only trusted, nonpersonal test images.

See the [hardware coverage and limitations](docs/HARDWARE.md) and
[optional engine build](docs/BUILD.md#cpu-engines).

## Use it with an AI assistant

An AI assistant on the same PC can work in your open window. It can read
what the virtual TV does, look at its picture, press keys, change cables
and wait for the result, while you watch or work beside it.

1. Choose **AI access** at the top of the window, then **Read only** or
   **Read and control**. The button shows when an assistant is connected.
   It starts as **Off**, and the app keeps your choice for later starts.
2. Choose **Connect an assistant…** in the same menu. It shows the command
   for this installation, settings for other clients and a connection test.
   In the checkout folder, these are the commands for Claude Code and Codex.

   ```sh
   claude mcp add --scope user lumo-tv-emulator -- "$PWD/desktop/lumo-tv-emulator" mcp
   codex mcp add lumo-tv-emulator -- "$PWD/desktop/lumo-tv-emulator" mcp
   ```

3. Start a new session in your assistant and say what you want, such as
   "Connect the moving pattern to HDMI 5, select it and show me the picture."

`lumo-tv-emulator mcp` is a [Model Context Protocol](https://modelcontextprotocol.io/)
server on standard input and output. Your assistant's client starts it and
stops it. It opens no network port and needs no extra packages. The TV
keeps running when the assistant leaves.

An assistant controls this emulator only, never a physical TV. It has no
tool to open firmware, choose the network or end your session, and it never
replaces a file. To let it save pictures or cards, start the app with
`--save-folder DIR`. It can then add new files to that one folder. A picture
shows whatever the TV shows, including private data on your card.

This works on the hardware bench and with running TV software. See [all
tools, scripts and sessions without a window](docs/BUILD.md#ai-assistants-and-scripts).

## Contributing

Use synthetic fixtures. Keep private images, account data, device captures,
downloaded SDKs and binaries out of commits and issues. Run `make test`
and the relevant [device checks](docs/BUILD.md#tests) for your change.

## License

Original work is licensed under [GPL-2.0-or-later](LICENSE). Upstream components
retain their own terms. See [licensing and attribution](NOTICE.md).

This is an independent project. The manufacturers and services mentioned
here are unaffiliated with Lumo TV Emulator.
