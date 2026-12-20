# Emulator roadmap

The target for normal M60-D1 stock startup is the language wizard.
The [boot observations](HARDWARE.md#local-boot-observations) distinguish
a prepared offline checkpoint from a fresh public installation. Neither
an emulated device nor a driver in multi-model firmware establishes what
the physical TV does.

## Remaining work in order

1. **HDMI 5 visibility.** The [panel report](HARDWARE.md#comparing-hdmi-5-layers)
   separates the pixels, per-processor visibility writes, latched slot and
   opacity request. The generated guest now checks opaque black, an
   in-place clear, an explicit hide and a return through HDMI 1.
   The missing comparison is a stable stock chart under a clear cover before
   Menu, during Menu, after dismissal and on return via HDMI 1. Verify the
   stock priority and blending equation before changing either.
2. **Display timing.** The [matched boots](HARDWARE.md#fresh-installation-comparisons)
   show the first primary flip on either side of the first IRQ 116 unmask.
   The interval report separates mixer skips, panel interrupts, receiver
   lock and CPU acknowledgment delay. It now checks lock and matching
   timing reads at each masked IRQ rise as well as both endpoints.
   Compare a stock boot with a source locked during that interval.
   The 60 Hz mixer boundary is provisional.
3. **Boot reliability.** Repeat fresh boots from the same initial card
   and compare the first screen, C52 stop signal, request times and restart
   counts. A completed watchdog request cannot establish why power dropped.
   Keep cold boots separate from restarts that retain the controller.
4. **Graphics.** Strided and clipped 2D operations have pixel checks,
   including disjoint rows within overlapping address ranges. Use the
   rejection counters to select additional commands, shaders, textures
   and blend modes. Keep checksums and mapped-memory tests for each.
5. **HDMI audio.** The synthetic loop checks the AV processors and
   amplifier settings. Stock main-receiver PCM reads and converter timing
   reads are observable separately. Establish a complete HDMI 5 audio
   status read and trace sample delivery through AV, amplifier, speakers
   and digital output. Register activity alone cannot establish playback.
6. **USB and converter.** The synthetic boot reads FAT32 sectors through
   EHCI0 and xHCI, including rereads and gaps. The combined Broadcom radio
   stays on internal EHCI1.
   Physical socket order and secondary SPI programming remain unverified.
   Distinguish [file reads](HARDWARE.md#reading-the-bench) from installation.
7. **UHD and HDR.** Compare captured timings with the EDID bandwidth,
   chroma, bit depth and HDR declarations for each input. The generated
   HDR10 decoder check runs separately. Stock panel output, HDR metadata
   processing and tone mapping still need evidence.
8. **Other peripherals.** The stock PS8409 driver accepts
   [address `0x4c`](HARDWARE.md#unanswered-address-0x4c). Establish
   which driver issued the unanswered requests on i2c-1 before adding
   a responder. The stock guest read the JSA1130 at `0x44` across its
   full range without dimming SPI transfers. Check the same sequence
   with auto-brightness known to be active. Lux calibration is unknown.
   The generated guest exercises Ethernet DMA and reads the internal
   radio descriptors. Verify stock throughput and radio data transfer.
   The demultiplexer, analog and optical paths need independent observations.
   Keep DRM and secure-world limits explicit in boot reports.
