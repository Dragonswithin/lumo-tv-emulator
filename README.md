# Lumo TV Emulator

[Project page](https://lumotv.org/emulator/) · [Build guide](docs/BUILD.md) · [Hardware coverage](docs/HARDWARE.md)

Explore the hardware of a VIZIO M60-D1 on a Linux desktop. Connect a
virtual HDMI source, inspect a test pattern at native resolution, send
infrared keys and hold combinations of the TV’s rear buttons.

![The hardware bench showing a generated test chart, rear buttons and the virtual infrared remote](docs/hardware-bench.png)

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

1. Open **Ports** and select **HDMI 5**. Choose **Test pattern** and then
   **Select HDMI 5**. The remote sends a virtual infrared frame.
2. Change the resolution, refresh rate or color sampling. Use **1∶1** and
   drag the chart to inspect fine detail. Unplug the source with **Disconnected**.
3. Attach the light sensor, move the slider and compare the raw sample in
   **Board monitor**. Hold two rear buttons to inspect the keypad voltages
   as ADC counts.

Use `make install` for a per-user launcher pointing to this checkout.
`make uninstall` removes that shortcut.

To build a **Linux hardware preview** with a standalone per-user install,
run `make preview` in a clean checkout. The archive includes the bench
and its source. It requires Python and PySide6 on the destination PC.
See [preview installation and checks](docs/BUILD.md#linux-hardware-preview).

## Bring your own firmware

**VIZIO M60-D1** is the first supported model. Choose the TV separately
from its firmware. There is no list of permitted firmware versions.
The emulator can use a complete eMMC image in raw, gzip or ZIP form.
A USB update needs a compatible base installation.

To identify a file without starting the TV, use

```sh
python3 -B -m sim --model M60-D1 --check-firmware path/to/firmware.zip
```

See the [firmware guide](docs/BUILD.md#local-guest) for the layout,
the difference between a card and an update, and what gets checked.

## CPU emulation

The optional build combines four ARM Cortex-A9 cores and two MIPS media
processors in QEMU with a C52 controller in uCsim. It can attempt a cold
boot from a compatible card you have the right to use. The original file
stays read-only. Closing the app discards the working copy.

After [building the engines](docs/BUILD.md#cpu-engines), choose
**Boot card…** on the bench. You can select the guest speed and keep
your current virtual connections.

- **Run CPU demo** boots an [original program](demo/) without a TV
  image. With Clang and LLVM installed you can also run `make demo`.
  Press **OK** on the remote when the orange diamond appears. Press
  **Input** below the screen for three color bars. Press the rear
  **Power** button twice, once for standby and once to wake.
- **Boot card** starts a disposable copy of your own compatible full
  card. You can cancel while the working copy is being prepared.

`make check-boot` checks the demo automatically, including all four
ARM cores, both media processors, the C52, infrared decoding, a GPU
shader draw and a standby and wake cycle.

**Experimental.** The public engines reached the language wizard on a
private offline checkpoint. Right and Left on the virtual remote changed
the on-screen selection. A stock installation with its original service
configuration has yet to reach that screen in the public launcher.
See [both boot results](docs/HARDWARE.md#local-boot-observations).

The project includes no TV firmware, provisioned device identity, keys,
accounts, certificates or online services. The launcher keeps guest networking
isolated. Use only trusted, nonpersonal test images.

See the [hardware coverage and limitations](docs/HARDWARE.md) and
[optional engine build](docs/BUILD.md#cpu-engines).

## Contributing

Use synthetic fixtures. Keep private images, account data, device captures,
downloaded SDKs and binaries out of commits and issues. Run `make test`
and the relevant [device checks](docs/BUILD.md#tests) for your change.

## License

Original work is licensed under [GPL-2.0-or-later](LICENSE). Upstream components
retain their own terms. See [licensing and attribution](NOTICE.md).

This is an independent emulator. VIZIO and the named services are unaffiliated
with the project.
