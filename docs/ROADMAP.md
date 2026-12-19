# Emulator roadmap

Open work on the M60-D1 device models. Each item keeps three things apart:
a device observed on the physical board, a driver present in the stock
multi-model firmware, and a response the emulator simulates for testing.
Stock-OS boots are run from the private research checkout through these
engines; the target for a normal boot is the stock language wizard.
Measured hardware facts come from that research, never from the emulator.

1. **GPU and display timing.** Keep pixel checksums and mapped-memory
   tests for packed textures. The stock startup display wait occurs while
   the guest masks IRQ 116 (see [Display timing](HARDWARE.md)). Compare
   measured source timings with the mixer and interrupt controller counters
   before changing the provisional 60 Hz mixer boundary: one shared IRQ
   count cannot separate source, phase and mask effects. Investigate
   unsupported shader, blend and 2D operations and keep unsupported paths
   visible in the GPU report.
2. **Board devices.** Use **Events** to find I²C addresses without a
   responder. The stock board selects the JSA1130 driver at `i2c-1`
   address `0x44`; check the optional input under a nonzero
   auto-brightness setting and trace any panel commands. Sensor
   calibration needs separate hardware measurement. Verify the two
   external USB socket assignments and keep the combined Broadcom radio
   on its internal port.
3. **Video and sound.** Extend the HDMI checks from timings and generated
   patterns to the guest's capture path. Model bandwidth, chroma and HDR
   limits per input. Trace silent HDMI stereo through the AV processor to
   the amplifier, speakers and digital output. Analog and optical
   connections currently track presence only.
4. **Other processors and peripherals.** Cross-check display, AV,
   controller, Ethernet and demultiplexer activity with workloads that
   exercise them. Keep DRM and secure-world limits explicit when
   describing a boot.
