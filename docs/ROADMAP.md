# Emulator roadmap

The [handoff](HANDOFF.md) records the state of the M60-D1 work, the last
checks and what is still open.

A [fresh stock installation reaches the language wizard](STARTUP.md#fresh-installation-to-the-language-wizard)
at normal speed, and the TV runs through
[SmartCast Home and its everyday features](STARTUP.md#stock-features).
Both need documented guest-file changes, because the secure world and the
factory's keys [cannot be emulated](STARTUP.md#not-emulated).
The [boot observations](HARDWARE.md#local-boot-observations) distinguish
a prepared offline checkpoint from a fresh public installation. Neither
an emulated device nor a driver in multi-model firmware establishes what
the physical TV does.

## Remaining work in order

1. **Display composition.** The [stock HDMI comparison](STARTUP.md#stock-hdmi-and-menu-comparison)
   now passes on a prepared card. The chart survives the trip through
   HDMI 1 and 5, the menu responds to Down, and Exit restores all chart
   pixels. The [visibility controls](HARDWARE.md#comparing-hdmi-5-layers)
   distinguish a closed secondary plane from an enabled black screen.
   Screen Off still blanks every pixel until the guest restores video.
   Find a stock transition with two enabled, overlapping full-size layers
   before changing the priority or blend equation.
2. **Display timing.** [Startup timing](HARDWARE.md#reading-the-bench)
   pairs the first flip, overlay, valid EDIDs, locks, reads and routes
   with the C52 clock. In [four stock boots](STARTUP.md#irq-116-during-startup)
   the guest flipped the primary before re-enabling IRQ 116. The
   driver can wait for source 2 before re-enabling that interrupt.
   The physical shared IRQ rate alone cannot determine source phase.
   [Video timestamps](STARTUP.md#video-timestamps) use the display
   processor's 400 MHz scale. The [two programmed clocks](STARTUP.md#display-processor-and-panel-clocks)
   follow the guest's vertical trim for every input and for
   [decoded video](STARTUP.md#decoded-video-2160p-and-120-hz), including two
   panel frames per picture of a film. Both [mixer interrupts](STARTUP.md#mixer-interrupt-rates)
   run at the rates measured on a TV, also on
   [HDMI 5](STARTUP.md#hdmi-5-and-the-background-receiver) and without an input.
   The rates for [interlaced inputs](STARTUP.md#interlaced-line-limits) and
   [PC timings at 70 to 75 Hz](STARTUP.md#pc-timings-near-60-hz) come from the
   stock display program, and a stock guest runs at them. They were not measured
   on a TV. The shared 60 Hz clock is left for the time
   before the guest sets up the display. Establish the output rate through
   the converter. A race in the stock software explains the [occasional missing
   HDMI 1 profile](HARDWARE.md#hdmi-checks).
   [Host waits](STARTUP.md#slower-guest-clocks-and-host-waits)
   now follow the guest speed setting. [Device deadlines](STARTUP.md#device-deadlines)
   reduce the polling delay for media timers, display edges and I²C.
   [Display CP0 Compare](STARTUP.md#display-cp0-compare) now signals
   the interrupt controller on expiry and acknowledgment.
   Long ARM mixer delays under load still need investigation.
   The [ARM board timer](STARTUP.md#arm-board-timer)
   preserves its phase and raises a pending IRQ 57 on unmask.
   [C52 timers](STARTUP.md#c52-idle-and-wake) can now wake the
   controller from IDLE.
3. **Boot reliability.** Separate a reset before the first 25-second
   watchdog request from a running application with a blank display.
   [Matched starts](STARTUP.md#matched-starts-with-an-empty-factory-filesystem)
   track stop signals, request gaps and first screens. The controller
   retains its clock on a warm restart and starts over on a cold boot.
   [Full-sector transfers](STARTUP.md#full-sector-emmc-transfers) reduced
   the delay to the first flip. Coalescing [ARM event wakeups](STARTUP.md#arm-event-wakeups)
   shortened the gap to the first application watchdog request in
   normal-speed trials. Two [fresh boots with the combined changes](STARTUP.md#startup-with-the-combined-changes)
   reached nine application requests each without a reset. Under
   [limited CPU time](STARTUP.md#limited-host-cpu-time) one normal-speed
   boot stopped before its first application request. A later set
   reached five or more requests at all three speeds. Now the
   [three QEMU clocks follow the controller](STARTUP.md#keeping-the-processors-together)
   during host scheduling delays. Compare **C52 lag**, **Peak lag**
   and **Board delay** when checking for host contention. The
   [ARM work comparison](STARTUP.md#arm-work-before-the-watchdog-deadline)
   found the highest instruction count in a boot that reset. Identify
   waits and scheduling delays before using throughput to predict progress.
   [Setup after a normal shutdown](STARTUP.md#setup-after-a-normal-shutdown)
   can retain Welcome, leave burn-in off and still withhold application
   startup. Without the guest change the original services still wait for
   the [local API certificate](HARDWARE.md#local-api-certificate-not-emulated).
4. **Graphics.** Home, the settings, the media player and the apps no
   longer draw anything that the models reject. Function calls in pixel
   programs stay refused, because the stock compiler never makes one. Look
   at the rejection counters for anything else. Keep checksums and
   mapped-memory tests for each operation.
5. **Sound.** PCM from files, apps, live channels and all five HDMI
   inputs [reaches the speakers](HARDWARE.md#hdmi-sound) with the stock
   volume and balance. The [optical output](HARDWARE.md#optical-output)
   sends PCM or the AC-3, E-AC-3 and DTS bursts that the stock firmware
   packs. A stock guest sends PCM and AC-3 there, and turns E-AC-3 into AC-3.
   DTS was not tried. Its assumptions still need a real receiver.
   AC-3 and E-AC-3 from HDMI play on the speakers. While E-AC-3 comes in,
   the optical socket is dark. A sound bar on a TV was silent too, which does
   not show whether that socket was dark. The audio processor's [SRS
   effects](HARDWARE.md#sound-processing) and equalizer curves are
   approximations until somebody measures a TV.
   The converter's reply for HDMI 5 gives only whole kHz.
6. **USB and converter.** The stock player [plays files](STARTUP.md#usb-media)
   from a drive on EHCI0 or xHCI. The combined Broadcom radio stays on
   internal EHCI1. Physical socket order, installing an update and
   secondary SPI programming remain unverified.
7. **UHD and HDR.** 2160p HEVC files and 2160p60 HDMI pictures have the
   right geometry, and the stock software recognizes an
   [HDR10 or HLG source](HARDWARE.md#signal-formats). Compare captured timings with the EDID bandwidth,
   chroma, bit depth and HDR declarations for each input. Stock panel
   output, HDR metadata processing and tone mapping still need evidence.
8. **Other peripherals.** The stock software finds and controls the [virtual
   HDMI-CEC devices](HARDWARE.md#hdmi-cec-wire). Its audio return
   channel carries the optical signal, which is inferred. Look for physical
   evidence of the [HDMI 1 retimer](HARDWARE.md#hdmi-1-retimer), which so far
   rests on the stock software's board table. The [backlight
   model](HARDWARE.md#panel-backlight) needs measured light from a panel, and
   the light sensor's lux calibration is unknown. Verify stock Ethernet
   throughput and Wi-Fi data transfer. Test Bluetooth with
   [Lumo TV](https://github.com/Dragonswithin/lumo-tv/blob/main/docs/bluetooth.md), because the stock software leaves it switched off. Its
   labs use four simulated peers over a software link, and the modeled
   controller holds one link. The broadcast, analog and optical
   paths need independent observations. Keep DRM and secure-world limits
   explicit in boot reports.
9. **Speed.** With the current [ARM engine](HARDWARE.md#arm-engine) and
   [standby controller](HARDWARE.md#standby-controller) the development host
   runs Home at normal speed, [about as fast as a TV](STARTUP.md#speed-beside-a-tv).
   It needs about four host processors for that, one of them for the polling of
   the AV core. A smaller computer needs a [slower
   clock](STARTUP.md#effects-of-the-slower-clock).
   When other programs keep the host busy, the guest's clock holds its set
   pace while its processors wait for a core, so
   [SmartCast's deadlines pass](STARTUP.md#effects-of-the-slower-clock)
   before the work is done. Look into slowing that clock by itself then.
10. **Agent access over MCP.** An AI assistant can use the emulator as a
    person does, through [one local MCP server](BUILD.md#ai-assistants-and-scripts)
    on stdio. The window, a command line and the server share one command
    list. The server joins the open window or runs a session of its own.
    Every command and its refusals are tested on the hardware bench or
    with stand-in processors. The ones that change something are compared
    with the window's controls. On a running stock guest they pressed keys,
    held buttons, changed cables, CEC devices, USB drives and light, waited,
    read the board, saved pictures and a complete card, and took the TV to
    standby and back. It is still open to check
    - what the firmware does with typed text.
    - a cold boot, and cancelling the save of a complete card. Both work from
      the window with a generated guest.
    - `mcp --demo` and `mcp --card`, including the removal of the working
      card.

    These limits stay. Access is off until the user turns it on. That choice
    is kept, and only the window's menu changes it. There is no network
    listener. The user names the card and grants the folder
    for new files. The network choice stays under the user's control. The
    tools reach the emulator only, never a physical TV. Stock log text, card
    contents and device identifiers are not returned. Ask before adding an
    MCP dependency.
