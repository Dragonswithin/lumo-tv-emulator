# M60-D1 display and startup measurements

The emulator can show HDMI and menus with previously initialized data.
A fresh installation reaches the language page at normal speed once the
local API's external listener is removed. That listener needs a
certificate that [cannot be emulated](HARDWARE.md#local-api-certificate-not-emulated).
Without the change, the installation waits for the local service after
the TV application starts. See [Local boot observations](HARDWARE.md#local-boot-observations)
for the differences between those cards and a separate offline setup
checkpoint.

| Question | Comparison |
| --- | --- |
| Which features of the stock TV work in the emulator? | [Stock features](#stock-features), including [what cannot be emulated](#not-emulated) |
| Can a fresh installation reach the language page? | [Fresh installation to the language wizard](#fresh-installation-to-the-language-wizard) |
| Did the controller restart the board? | [Fresh boots with the combined changes](#startup-with-the-combined-changes) and [earlier starts at three speeds](#matched-starts-with-an-empty-factory-filesystem) |
| Can the main board run ahead of the controller? | [Clock pacing and simulated stalls](#keeping-the-processors-together) |
| Does a higher ARM instruction count predict a successful boot? | [Work during the 40-second window](#arm-work-before-the-watchdog-deadline) |
| Can the guest draw over HDMI 5 and return to video? | [Input switches, menus and Screen Off](#stock-hdmi-and-menu-comparison) |
| When does Menu become visible? | [First and repeated presses](#menu-response-on-hdmi-5) |
| Did the guest enable the mixer interrupt? | [IRQ 116 and the initial display wait](#irq-116-during-startup) |
| Do the display's interrupts run at the TV's rates? | [Mixer interrupt rates](#mixer-interrupt-rates) and [the rate for each input](#display-processor-and-panel-clocks) |
| Does film timing reach the display processor? | [Input timestamps](#video-timestamps) and [independent output clocks](#display-processor-and-panel-clocks) |
| Can a locked input still have no picture? | [Standard definition input changes](#standard-definition-input-changes) |
| How soon does the emulator deliver a scheduled edge? | [Timer, display and I²C deadlines](#device-deadlines) |
| Which changes reduced startup delay? | [Sector transfers](#full-sector-emmc-transfers), [ARM wakeups](#arm-event-wakeups) and [host waits](#slower-guest-clocks-and-host-waits) |

Stock observations used group 215 on disposable cards with the
original services. **Fresh** starts with the published empty factory
filesystem. **Initialized** restores anonymous writable data from a
card past setup. These measurements span several emulator builds
and include controlled comparisons with earlier code. They do not
predict physical startup, recovery or refresh rates. No card or
vendor program is distributed here.

Each processor starts its own clock. Compare intervals on the same
clock. A main board reset restarts the ARM and display clocks while
the standby controller (C52) keeps counting. A cold boot restarts
the C52 too. The [board monitor](HARDWARE.md#reading-the-bench)
explains the counters. The [generated CPU check](BUILD.md#firmware-free-boot-check)
runs without a stock image.

## Stock features

These runs took the stock SmartCast interface through its everyday
features on December 21 and 22, 2026. They used the group 215 card with the
[guest-file changes](#guest-file-changes) below, converter 39, four ARM
cores, a visible window, the Ethernet uplink and a
[slowed clock](#effects-of-the-slower-clock), `--clock-divisor 4` at first
and 2 later. The VIZIO and Google terms, viewing data and activity data
were accepted on the card. No account was created and no app was signed in
to.

### Feature results

| Feature | Result | Limits |
| --- | --- | --- |
| SmartCast Home | Draws, follows the remote and opens every page of its side menu: Search, Live TV, Free Movies & TV, Browse, Apps, Settings and Extras. Trailers play in the page | The web shell restarts after most apps. Home then takes one to two host minutes to return, or longer on a busy host |
| Picture settings | All subpages open. Brightness 50 to 54 turned the mode into `Standard*` | [Local dimming](HARDWARE.md#panel-backlight) is approximate and was added after this run |
| Audio settings | Volume, balance, mute and speakers reach the [audio processor and amplifier](HARDWARE.md#hdmi-sound). An equalizer preset redraws its bands. The equalizer, **Surround Sound** and **Volume Leveling** change the [speaker sound](HARDWARE.md#sound-processing). The last two are approximations | **Digital Audio Out** selects what leaves the [optical output](HARDWARE.md#optical-output) |
| Network settings | DHCP off with a static address, then on again. The connection test finds the DNS and time servers | It shows a few kb/s, because VIZIO's speed-test address only returns an error page, also to the host |
| Timers, System, Reset & Admin | All pages open, including the support code. The update check reports an up-to-date TV. Sleep timer, time format, language, aspect ratio, power mode and power indicator changed and were set back | The serial number is blank |
| Input Settings | A renamed input shows its name in every list, a hidden one leaves them. **Full UHD Color** raised the EDID limit of its port. The menu has it for HDMI 1 and 5 only | |
| Closed captions | Turned on and kept | No captioned broadcast to show |
| User Manual | The web page opens and names this model | |
| HDMI 1–5 | Pictures up to 2160p60 with [sound](HARDWARE.md#hdmi-sound) from 32, 44.1 and 48 kHz sources, and Dolby Digital and Dolby Digital Plus | One of HDMI 1–4 at a time. DTS is not offered |
| Unused HDMI and component inputs | Show **No Signal** and count down to Home | |
| Volume bar, mute, input list | Draw over HDMI and apps | |
| HDMI-CEC | Every mode is accepted. Discovery finds the [virtual player and sound bar](HARDWARE.md#hdmi-cec-wire) and controls both. A player can wake the TV and turn it off. With nothing connected, discovery ends with **No CEC devices are connected** | No sound through the return channel |
| Front buttons | Volume, input and both held combinations work, including the ten-second factory reset | |
| Search | The on-screen keyboard and the start page work. "98" found films, series, channels and videos | VIZIO's service answered most titles with an empty list. A plain request from the host got the same answers |
| USB drive, apps, phones | See the sections below | |

### Apps

Each app was started from its Home tile and left with the Home key. None
was signed in to.

| App | How far it went |
| --- | --- |
| YouTube | **Watch as guest** opens its home page. Shorts play with sound. Most videos first ask for a sign-in, a rule of the service |
| YouTube TV | Start page, with the service's notice that it no longer supports this model |
| WatchFree+ | Guide and number pad. Unprotected channels play with sound, up to 720p. The app opens on channel 498, which is [protected](#not-emulated) and stays on its loading screen. OK opens the guide from there. On December 22, 2026, 17 of its 563 channels were protected |
| WatchFree+ On Demand | Catalog and title pages. The advertisements before a film play with sound. The film itself is [protected](#not-emulated) |
| Xumo Play | Guide with a live preview, then the news channel in full screen |
| iHeart | Home page without an account through **Maybe later**. Live radio plays with its player page |
| Pluto TV | Guide with its channels. The one it opens is [protected](#not-emulated), which the app reports as error 3304 |
| Apple TV, Tubi, ESPN, Starz, Sling, Fandango | Home page with its rows and pictures |
| Peacock | Start page with its plans and sign-in |
| Prime Video | Sign-in page and catalog. Playback first asks to correct the [device time](#effects-of-the-slower-clock) |
| Disney+, Paramount+, Hulu, Fox One, fubo, Crunchyroll | Start page with sign-up and sign-in, animated in some |
| Angel | Start page with a code for signing up |
| HBO Max, discovery+, The CW | The app's own terms of use, which were left unanswered |
| Netflix | Exits at once, [not emulated](#not-emulated) |

### USB media

A generated FAT32 drive appears as an input after `usb` is plugged in.
The stock photo, music and video lists open it.

| File | Result |
| --- | --- |
| H.264 in MP4, HEVC 720p and 2160p 10-bit, VP9 720p and 2160p | Play to the end with sound in step, then the next file starts |
| HEVC in a transport stream | Plays through the [transport processor](HARDWARE.md#video-decoding-and-scan-out) |
| H.264 at 1080i in a transport stream | Plays, one picture per field, through the [de-interlacer](HARDWARE.md#de-interlacer) |
| Dolby Digital and Dolby Digital Plus sound | Plays on the speakers and leaves the [optical output](HARDWARE.md#optical-output) |
| MP3 | Plays. A 440 Hz tone reached the [amplifier](HARDWARE.md#hdmi-sound) on both channels, without a gap in the 9.7 seconds recorded. Volume and mute act on it |
| JPEG | Shows |
| MPEG-1 and MPEG-2 video | Refused by the stock player |

### Phones, Cast and Bluetooth

- **Pairing.** `PUT /pairing/start` on the local API's loopback port shows
  the four-digit code over Home. A phone cannot reach the API, because the
  card has no external listener.
- **Cast.** A sender on the emulator's virtual network found the TV
  through mDNS (`_googlecast._tcp`, `_viziocast._tcp`) and read
  `/setup/eureka_info`. The TV does not answer SSDP. Google's cloud
  registration refuses the guest, so nothing was cast. Nothing on the LAN
  can see the TV: the uplink only carries outgoing connections.
- **Bluetooth.** Not expected to work with the stock software, which
  starts with its [Bluetooth services switched off](https://github.com/Dragonswithin/lumo-tv/blob/main/docs/bluetooth.md#what-the-m60-d1-evidence-shows).
  The remote's Link key opens SmartCast Home, and no key reaches the stock
  pairing dialogs. Bluetooth is to be tested with Lumo TV on the emulator's
  [modeled controller](HARDWARE.md#hardware-coverage).

### Ambient light

With **Auto Brightness** set to Low, each change of the light level sent
one new value to the panel converter (command `0x060e`). A change of
picture mode sent the backlight level (`0x0600`) and the sensor mode
(`0x060d`). The converter's own program turns those numbers into LED
brightness. That program is not run, but the [backlight
model](HARDWARE.md#panel-backlight) repeats its calculation and the viewer
dims with it. These runs were made before that model.

### Guest-file changes

All changes were made on disposable cards. None is part of this
repository.

| Change | Reason |
| --- | --- |
| The local API's external HTTPS listener is removed from its configuration | Its certificate step [cannot be emulated](HARDWARE.md#local-api-certificate-not-emulated) |
| `sysapp` reads its secure-boot status from a file that holds `1` | The USB player only starts on a board that reports secure boot. The emulated fuses are blank |
| The AirPlay and HomeKit package is not mounted: its image is an empty file, while its version file and link stay | Its pairing service restarts every few seconds without the factory's Apple certificate. After 182 starts the TV's window manager crashed, which left the screen black and the remote dead. The physical TV has an empty mount point there. Without the version file the updater fetches the package again |
| Three protected-playback modules are removed | The secure world does not run. With them present, a protected live channel waited for an answer until the watchdog reset the board |
| The web shell's debugging switch is on | Reads the page and its errors. It changes no behavior |

### Stock behavior that looks like an error

- **MPEG-1 and MPEG-2 files** are refused because the player looks for the
  environment variable `SUPPORT_MPEG=1`, which nothing on the TV sets.
- **The web shell aborts** (signal 6) when some pages close. Its threads
  are cancelled in a way its C++ library does not support. The physical TV
  logged the same abort. The launcher starts it again.
- **The discovery service loops** after the network goes off and on. It
  uses one semaphore for address changes and for messages from the mDNS
  daemon, so an extra wake-up makes it believe the daemon restarted. The
  daemon itself keeps running.
- **HTTP 400 answers** from the local API and `errorCode:101` in
  WatchFree+ come from optional requests and have no effect.
- **No Signal** counts down and returns to Home by design.
- **Green bars** appear on HDMI 1 to 4 in some picture modes [without Game
  Low Latency](HARDWARE.md#green-bars-without-game-low-latency). The physical
  TV shows the same.
- **HDMI 1 without a valid profile** after some starts comes from [a race in
  the stock software](HARDWARE.md#hdmi-checks). A new start repairs it.
- **`storaged` keeps almost a whole processor busy**, on the physical TV as
  well. The web shell draws about 48 times a second even if nothing moves.
- **Video files list a length of 00:00:00.** The player asks the TV's
  FFmpeg library for a function that it does not contain.

### Not emulated

| Item | Reason |
| --- | --- |
| Protected playback (Widevine, PlayReady), including WatchFree+'s start channel | Needs the TV's secure world and factory keys |
| Netflix | Exits at once without the identity file that the factory writes for each TV |
| YouTube video as a guest | The service asks for a sign-in before most videos. Shorts play |
| Cast registration, HomeKit, telemetry with device certificates | Need factory certificates |
| The converter's start-up logo and its extra LED current for [HDR peaks](HARDWARE.md#panel-backlight) | Produced by the converter's own program and hardware |
| Update installation from the update agent | Needs a factory key |

### Effects of the slower clock

The runs above needed a slower clock. With the current [ARM
engine](HARDWARE.md#arm-engine) the development host runs Home at [normal
speed](#speed-beside-a-tv), and these effects only matter on a slower or
busier one.

At half speed the guest's clock loses every other second, at quarter speed
three of four, and its real-time clock falls behind. Prime Video then asks
to correct the device time, and signed log uploads are refused with HTTP
400. A live channel falls behind its broadcaster, whose list of segments
moves on at normal speed. After about a minute the next segment is gone.
The player waits 50 seconds and opens the channel again.

The launcher asks for the TV's local API once a second, 20 times, and
allows 15 seconds for the first page. If the API takes longer, the screen
stays black. At normal speed the API needed 17.8 seconds with the earlier
engine and needs 10 to 12 with the current one.

A busy host can still be too slow. The page then starts too late, or
misses the launcher's first check about five seconds after its start. The
launcher covers it with **SmartCast is loading** and leaves that there, even
when Home works behind it. Pressing Home does not help. Switching to an HDMI
input and then to Home loads the page again. A slower clock gives it more
time.

First setup is more sensitive, because the TV restarts its local API when
it is not ready about 47 seconds after the start. With three waiting tasks
for each of the host's processors that took longer at half speed after the
online update. The restarts never ended and the screen stayed black. The
card continued at quarter speed, where the API needed 29 to 47 seconds.
After the slowest start the TV left setup early and opened SmartCast,
whose terms page asks for a menu that does not open during setup. Turning
the TV off and on brought the setup page back.

### Emulator errors these runs exposed

Each of these stopped a feature, filled the guest's log with errors that
the physical TV does not have, or differed from a measurement on the TV.
All are fixed.

| What the guest showed | What the emulator lacked |
| --- | --- |
| Setup and Home stayed black, Chromium's GPU process restarted | [Shader branches, abandoned draws](HARDWARE.md#branches-and-abandoned-draws-in-the-smartcast-interface) and [programs with two textures](HARDWARE.md#general-pixel-programs-and-primitives) |
| A jump in a web video stopped its sound and held the picture for up to 40 seconds | The decoder went on from its own position after a flush, not from [the driver's](HARDWARE.md#video-decoding-and-scan-out) |
| YouTube stayed black, then the TV reset | [Tile write-back](HARDWARE.md#tile-write-back) flags and jobs with more than 512 pairs of triangles |
| Apple TV stayed on its logo | [Scaled sums in the pixel adder and chained command lists](HARDWARE.md#general-pixel-programs-and-primitives) |
| Xumo Play went black after its start screen | The driver's [depth reload](HARDWARE.md#tile-write-back), then a [work limit](HARDWARE.md#general-pixel-programs-and-primitives) below one page of the app |
| Pluto TV showed only placeholders. WatchFree+ On Demand went black when a film started | [Targets of up to 4096 pixels and programs that end early](HARDWARE.md#general-pixel-programs-and-primitives) |
| Angel stayed black | [Register copies in the pixel processor's store unit](HARDWARE.md#general-pixel-programs-and-primitives) |
| iHeart went black when its player opened | [Positions that are not numbers](HARDWARE.md#general-pixel-programs-and-primitives) |
| Some key presses had no effect | [Graphics jobs beside the ARM](HARDWARE.md#general-pixel-programs-and-primitives). A long picture held up the whole board, and the controller overwrote its message |
| Reset about 30 seconds after Home's first trailer | [The video decoders](HARDWARE.md#video-decoding-and-scan-out) |
| HEVC files reset the board or played at half speed | The media cores' [fixed memory windows](HARDWARE.md#hevc-decoder) and the time stamps' unit |
| `.ts` files hung the player | The [transport processor](HARDWARE.md#video-decoding-and-scan-out) |
| Playback never ended | The audio output's last burst |
| HDMI was silent, volume had no effect | [Capture stream 0 and the audio processor's gain](HARDWARE.md#hdmi-sound) |
| 2160p input was stretched | The two paths of the main scaler |
| Endless search for CEC devices | [The released CEC wire](HARDWARE.md#hdmi-cec-wire) |
| I²C errors on each switch to HDMI 1 | [The HDMI 1 retimer](HARDWARE.md#hdmi-1-retimer) |
| A live channel froze at its first advertisement, or after it skipped ahead | The decoder's [resolution event](HARDWARE.md#video-decoding-and-scan-out) and requests for certain kinds of pictures |
| The connection test found no time server | The virtual router dropped [ping requests](BUILD.md#network-uplink) |
| Films, 2160p and 100 or 120 Hz sources ran on a 60 Hz panel | [Decoded video as the panel's input, its other rasters](#decoded-video-2160p-and-120-hz) and the [long frame](#phase-step-when-a-film-starts) that starts a film |
| The mixer interrupted 60 times a second, the TV 108 to 120 times | [A clock for each part of the mixer](#mixer-interrupt-rates) |
| 180 of 12,874 copies of menu graphics failed in the USB player | [Copies from a padded image](HARDWARE.md#startup-and-scanout) |
| Reset after up to an hour of use | The second bank of hardware locks, and the [wake-up order](HARDWARE.md#locks-and-wake-ups-between-processors) of two ARM cores |

## Startup reliability

### Fresh installation to the language wizard

A fresh group 215 installation reached the language page at normal
speed on the current engines. The card was a disposable copy of the
published installation with converter 39, the original services and
an empty factory filesystem. One guest-file change applied: the
external HTTPS listener was removed from the local API configuration,
because its certificate step [cannot be emulated](HARDWARE.md#local-api-certificate-not-emulated).
The private stock harness ran its internal-listener setup trial with
factory preparation. It used a scratch copy with its engine pins set to
this tree's build.

The guest first left factory burn-in with its own power handler and
saved its settings. The cold start that followed was offscreen with
no remote input. Times are wall seconds from that start.

| Event | Seconds |
| --- | ---: |
| Lighttpd executable started | 18.58 |
| SCPL backend executable started | 19.19 |
| Display synchronization timeout | 19.63 |
| TV application started | 21.40 |
| First-run wizard requested | 44.85 |
| Local API state callback entered | 47.16 |

The launcher saw the local API ready and did not withhold startup. The
language page showed English highlighted. The final frame stayed the
same for 755 samples over 391.7 seconds. The controller received 68
application watchdog requests. There was no board restart or Linux
stall. The harness restored the installation and verified every sector.

An earlier attempt on the same build also requested the wizard, at
55.01 seconds. A host memory guard stopped it before the page could
appear. Host-wide swap use had grown by 9 GiB, with 21 GiB still
available.

Two diagnostics remained. Neither is an emulator defect.

- **Display synchronization timeout.** The stock `ge2d` driver's
  `tgd_wait_for_vsync` waits up to ten kernel ticks for a vsync count.
  Only the IRQ 116 handler advances that count. The driver masks
  [IRQ 116](#irq-116-during-startup) itself while it initializes
  graphics. In this run the message followed DirectFB creation by
  0.95 seconds. The emulator applies the mask the guest requests.
- **Update service not initialized.** `sysapp` logs `ULI init is not
  done` when it queries the update library before that library has
  started. The same message block includes `ULI NetworkUp is not Done`,
  which fits a TV with no network.

**Physical TV comparison.** With the owner's approval, the networked
M60-D1 was checked with read-only log reads over SSH and restarted
twice with its normal `reboot` command. Nothing was written to the set.

- Its kernel log contained `ge2d.drv  wait_for_disp_vsync timed out!`
  at 8.237 seconds in the boot already running and at 8.183 seconds
  after a restart. The display synchronization timeout is stock
  behavior.
- A second restart streamed the application log from 15 seconds after
  boot. At 18.49 seconds `sysapp` logged `ULI NetworkUp is not Done`,
  and then `Uli_NetworkUpThread` logged `ULI agent is Initialized`. The
  update agent initializes only after the network comes up. The emulated
  guest has no network, so its agent never initializes and later queries
  log `ULI init is not done`. The networked TV did not log that line in
  this boot. A TV without a network connection was not observed.

The certificate checks stay unverified by design, because the changed
configuration never reads the certificate.

### Startup with the combined changes

These offscreen runs used the [sector transfers](#full-sector-emmc-transfers),
[ARM event changes](#arm-event-wakeups) and [separate display clocks](#display-processor-and-panel-clocks)
together. The group 215 card had its original services and empty factory
filesystem. The normal-speed runs began with identical copies and RGB
charts on HDMI 1, 2 and 5. The half-speed pair began without cables and
kept its working card through a [normal shutdown](#setup-after-a-normal-shutdown).
All times are C52 seconds from the start of that controller.

| Boot | First 40 s | First 25 s | Setup announced | First local API restart requested | 25 s requests by end |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1× fresh | 12.191 | 31.106 | 26.065 | 53.311 | 9 by 74.777 |
| 1× repeat | 11.845 | 31.447 | 29.080 | 50.258 | 9 by 74.803 |
| 1/2× fresh | 6.126 | 17.771 | 12.941 | 41.049 | 12 before shutdown |
| 1/2× cold | 3.746 | 14.695 | 9.924 | 38.049 | 18 by 101.474 |

Both normal-speed boots ran through the color cycle without a controller
reset. At half speed the virtual panel Power button at 65.003 s blanked
the picture. The controller stopped the main board at 79.240 s. Welcome
remained enabled and burn-in stayed disabled on the cold boot. The mixer
and panel each serviced 6,064 boundaries without a skip on that boot.

In each start, periodic samples of stock diagnostics recorded 20 waits
by the launcher for a local API. Three starts explicitly reported that
the launcher withheld application startup. That message was absent on
the normal-speed repeat. The cold boot had three requests to restart
the local API. None of the four starts produced a language page. A
request does not show that the service restarted or explain the wait.
The controller continued to receive application requests throughout
the wait. This is a separate outcome from the early resets above.

Two more normal-speed starts used no HDMI cables. One had a disconnected
Ethernet port. The other used an isolated virtual Ethernet link with
no shared host network or host resolver. The simulator queued two DHCP
replies at 13.373 and 13.391 C52 seconds. That count cannot establish
delivery or acceptance. Both starts recorded 20 local API waits, a
launcher decision to withhold startup and two requests to restart the
API. By 87.8 s both had 12 application watchdog requests, no controller
stop, no skipped mixer or panel boundaries and no language page. Adding
this virtual link was insufficient to reach setup in this comparison.

### Limited host CPU time

Three fresh runs with HDMI 1, 2 and 5 restricted just the emulator
and its observer to four logical CPUs on the same host. The guest kept
its four ARM cores, two media CPUs and C52. This comparison predates
the direct [C52 lag measurement](HARDWARE.md#reading-the-bench).

From the first sample with a running mixer, each new sample compared
the elapsed time on the latest ARM mixer frame with the elapsed C52
time. **Lead** is the largest difference in these samples, taken every
five guest seconds on the scaled host clock. The counters have
independent origins. All other times use C52 seconds.

| Speed | Lead | First 40 s request | First 25 s request | Outcome |
| --- | ---: | ---: | ---: | --- |
| 1× | 22.453 s | 22.480 | — | Stop at 63.844 |
| 1/2× | 0.565 s | 18.656 | 50.340 | Four requests by 71.296 |
| 1× repeat | 41.029 s | 22.702 | — | Still running at 47.169 |

In the last run the mixer advanced 85.950 seconds while the controller
advanced 44.921. Ending the test after 91 host seconds left less than
25 controller seconds after the 40-second request. This is an
incomplete observation. The half-speed trial reached the application
and recorded 17 waits for the local API. No trial showed the language
page. The host was shared, so CPU availability could vary between runs.

Three later starts used the same four-CPU limit, fresh cards and
the same cables. This time the controller recorded its own peak
lateness at the pacing checkpoints. The first two request times and
end times are in C52 seconds. Each trial stopped after at least five
application requests and 48 C52 seconds, or earlier on a board stop.

| Speed in trial order | Peak lag | First 40 s | First 25 s | Requests at end | Host seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1× | 30 ms | 14.651 | 46.750 | 5 by 67.610 | 67.9 |
| 1/4× | 2 ms | 4.164 | 15.422 | 7 by 48.004 | 192.5 |
| 1/2× | 443 ms | 16.788 | 51.904 | 5 by 71.838 | 145.2 |

All three starts produced four valid main EDIDs. Neither display
counter recorded a skip, and the controller did not stop the board.
All three guests requested a local API restart. The quarter-speed
guest also reported withholding startup after 20 waits. None reached
the language page. The C52 process used 55.8, 60.6 and 142.5 host CPU
seconds respectively. Host conditions varied enough to preclude
ranking the speeds from one run each. Quarter speed gives more time
for emulation within each guest second, at the cost of a longer wait.

## Display composition and timing

### Stock HDMI and menu comparison

The following tests used separate disposable M60-D1 cards with the
published group 215 system and original services. Only writable data
from an anonymous, previously initialized HDMI 1 checkpoint was restored.
This represents a TV past setup. It cannot demonstrate a fresh installation
reaching the wizard. The two inputs carried 1080p60 RGB charts with
silent audio. Qt rendered offscreen and networking was off.

At half speed the old viewer had missed the short show and hide before
the full overlay appeared. The stock primary had both enables set.
The full secondary page stayed closed while changing from transparent
on HDMI 1 to opaque black on HDMI 5. During the first HDMI 5 visit its
address, flip count, descriptor and sampled mixer words stayed the same
before Menu, during Menu and after Exit. A viewer relying on a previous
full-page enable drew that retained black page over the menu.

At half and quarter speed, checking the primary enables as well restored
the HDMI 5 picture. In the quarter-speed run the converter requested
OSD off at 7.924 ARM seconds and on at 8.034 s. It kept source selector 1
on both HDMI paths and issued no separate OSD blanking request. The
video fill still went black during retuning. The following are stable
samples from that run. Times use the C52 clock.

| Action | C52 seconds | Composed output |
| --- | ---: | --- |
| Select HDMI 5 from HDMI 1 | 50.984 | Every chart pixel matched before Menu |
| Menu | 59.876 | Picture highlighted |
| Down | 70.339 | Audio highlighted |
| Exit | 84.615 | Every HDMI 5 chart pixel matched |
| Select HDMI 1 | 103.430 | Every HDMI 1 chart pixel matched |
| Return to HDMI 5 | 117.731 | Every HDMI 5 chart pixel matched |

The highlighted regions matched in the primary and the composed image.
Neither graphics plane needed a color key. This sequence only exercised
one open full-size plane. The driver settles the
[order of two open planes](HARDWARE.md#comparing-hdmi-5-layers). The general
blend equation is unresolved.

The same comparison passed at normal speed with the [programmed panel
clock](#display-processor-and-panel-clocks) and [ARM wakeup change](#arm-event-wakeups).
On this boot the first HDMI 5 chart matched at 89.574 C52 seconds.
The preview showed Picture at 105.142 s and Audio at 126.391 s. Every
HDMI 5 chart pixel matched at 148.676 s after Exit. The HDMI 1 chart
matched at 179.990 s and HDMI 5 again at 200.690 s. The display CPU
opened and closed the secondary plane once. Neither transition occurred
with a full-size secondary page selected. At 216.804 s the controller
had received 38 application requests. The mixer serviced 12,976 edges
and the panel 12,881.
Each recorded one skip.

In the quarter-speed trial the ARM recorded a primary flip at
7.933370 s during the first mask.
IRQ 116 resumed at 8.012416 s. A CPU accepted it 7.622 µs later, before
another rise. No receiver reported lock on the 270 masked pulses.
The mixer first observed HDMI 1 lock at 10.902 s, a matching read at
11.650 s and a panel route at 17.317 s. HDMI 5 locked at 21.783 s,
had a matching read at 25.384 s and was first routed at 47.317 s.
The saved driver disables the line during graphics initialization
and has a separate path to re-enable it. The emulator leaves both
operations under guest control.

A half-speed repeat started without cables. The primary showed
**No Signal - HDMI-1** at 32.552 C52 seconds. Connecting HDMI 1 at
37.553 s produced a full chart match at 44.307 s. Both pages were
transparent then. HDMI 5 was connected at 56.559 s and selected at
63.560 s. The cover went black, followed by the input banner. At
75.251 s every HDMI 5 chart pixel matched, despite an opaque black
page still in the closed secondary plane. In this boot the controller
received the 40-second request **before** the first flip.

**Screen Off on HDMI 5.** Three half-speed runs kept both cables
connected. Times use C52 seconds.

| Video timing | Full chart | Long Mute | Panel off | Exact chart after Exit | Picture after Menu |
| --- | ---: | ---: | ---: | ---: | ---: |
| 100 MHz | 58.978 | 66.004 | 68.681 | 82.186 | 93.969 |
| 400 MHz | 62.104 | 66.010 | 67.405 | 82.126 | 94.907 |
| 400 MHz, independent clocks | 55.516 | 66.012 | 67.306 | 82.141 | 93.922 |

Every output pixel was black with the panel off. In the first two
trials the video cover was clear and the same closed secondary page
contained opaque black through the chart, blank screen and menu.
In all three trials the display processor
completed one enable and one disable before the full page appeared.
No processor completed an enable while the full page was latched.

In another half-speed run the closed full-size page was transparent
on the first visit to HDMI 5 and opaque black on the second. The
chart matched at 52.587 and 183.232 C52 seconds respectively.
Between visits the preview showed Picture, then Audio. Exit restored
every chart pixel. At 95.296 s Screen Off blanked every pixel even
with both graphics pages transparent. Exit restored the chart at
109.230 s. The display processor completed one show and hide before
the secondary page was latched. The overlay selected source 0 and
the shared [color-key request](HARDWARE.md#comparing-hdmi-5-layers)
remained clear in the samples. Neither the local bit nor the key
request tracked the change to black. The mixer serviced 12,026
boundaries and the panel 12,021. Neither recorded a skip.

**Moving HDMI.** A separate half-speed run on the same initialized
card moved the target over the bars, with one black mark for HDMI 1
and five for HDMI 5. A second implementation calculated the target
position from the receiver picture number. All 86 distinct sampled
source pictures across four visits matched the expected pixels.
The observer compared the composed output with the source when the
menu and banners were gone. Times use the C52 clock.

| Event on HDMI 5 | First stable sample | Output |
| --- | ---: | --- |
| After selection | 50.473 s | Moving chart |
| Menu | 67.894 s | Picture highlighted |
| Down | 77.390 s | Audio highlighted |
| Exit | 87.558 s | Moving chart |
| Long Mute | 100.348 s | Every pixel black |
| Exit | 114.129 s | Moving chart |
| Return via HDMI 1 | 149.857 s | Moving chart |

The full overlay held opaque black during both HDMI 5 visits.
The primary selected source 2 and the overlay source 0. The sampled
post key, post alpha and source 0 key requests were all clear.
The host switched motion off at 159 s and the static picture matched
again. At 171.863 s the controller had received 32 application
requests. The mixer and panel serviced 10,286 and 10,282 boundaries
respectively, with no skips. This exercises the generated video
under the guest graphics. It does not test decoding a movie.

**Other stock menus.** At half speed, Input and Info did not produce
a visible full-size secondary layer in samples on HDMI 1 or 5. On
HDMI 5 a Menu press at 120.003 C52 seconds showed Picture at 120.606 s.
Every chart pixel matched at 128.639 s after Exit.

A separate HDMI 1 run stepped through the seven Menu headings. Each
highlight matched in the primary and the preview. Selecting User Manual
at 97.123 s left both pages transparent over a black video cover at
98.485 s. Reopening Menu showed User Manual highlighted at 119.767 s.
Selecting it again returned to black at 121.442 s. No manual page was
identified. Exit and a fresh HDMI 1 selection brought up primary
graphics, then left a black cover over the input through 169.140 s.
The controller had received 30 application watchdog requests by then.
No processor completed a secondary enable with the full page latched.

A repeat added a switch to HDMI 5 and back. The guest requested black
at 66.444 C52 seconds after the first User Manual selection. By
66.758 s both pages were transparent. The fourth video blank command
did not arrive until the switch to HDMI 5. The table follows the same
card through both input changes.

| Action | C52 seconds | Observed output |
| --- | ---: | --- |
| Menu again | 87.412 | User Manual highlighted |
| Select again | 89.018 | Black, both pages transparent |
| Exit, then select HDMI 1 | 124.564 | Black after the primary graphics disappeared |
| Select HDMI 5 | 144.355 | Cover cleared with the secondary page still black |
| HDMI 5 banner gone | 147.772 | Exact chart match |
| Return to HDMI 1 | 172.537 | Exact chart match |

All 15 paired status samples during the black cover showed both
receivers locked. The TV application requested two local API restarts
during that interval. The samples do not explain what happened to
the manual application. Back on HDMI 1, Menu showed the same highlight
at 189.865 s. Exit restored the chart at 198.747 s. Volume Down and
Volume Up with Menu open and again after Exit produced no full-page
secondary enable.

### Menu response on HDMI 5

Two boots used identical initialized cards at half speed. HDMI 1
started at 1080p60. The observer selected HDMI 5 at 1080p120 at
45 C52 seconds, opened Menu at 69, 83 and 97 s and sent Exit seven
seconds after each opening. The first boot used separate host clocks
and the second used [controller pacing](#keeping-the-processors-together).
The table shows **C52 milliseconds** after submitting each virtual IR
command. Host elapsed time was about twice as long.

| Boot | First Menu | Second Menu | Third Menu | First Exit | Second Exit | Third Exit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Independent | 2,212–2,234 | 354–375 | 346–368 | 305–327 | 221–253 | 231–262 |
| Paced | 483–514 | 394–407 | 329–350 | 757–778 | 254–277 | 245–267 |

Both boots kept the black secondary page closed throughout the
measurements. On the paced boot all three openings showed Picture
and every chart pixel matched after each Exit. The earlier observer
did not check the full frame after every press. At about 125 C52
seconds the two boots had 22 and 20 application watchdog requests
respectively.
Neither recorded a missed panel or mixer frame. First openings varied
much more than later openings. These two samples cannot attribute
that variation to pacing.

On the paced boot, the first Menu press reached the transmitter
within 2 ms. The first primary flip followed at 211–231 ms, then
the sampled primary alpha changed at 366–397 ms. On all three Exits
a flip interval overlapped the key press itself. A flip alone cannot
identify a response. Transmission includes the release interval and
can finish after the guest starts drawing.

**How to compare.** Use a stationary chart. Sample the composed
1,920 × 1,080 panel offscreen, starting before the key press and
continuing until the menu settles. The observer used a 165 × 165
square starting at (120, 225), averaged 3 × 3 groups of luma samples
and split the result into five strips of 11 columns. For each strip,
use the first and last eight samples to form two per-pixel medians.
Project the change from the initial image onto the difference between
the medians and divide by the squared length of that difference.
Reject strips with less than 10 levels of RMS contrast on a 0–255 scale.

Use the first four consecutive samples at or above halfway in each
strip. Take the latest of those five crossings. The intervals above
span the start of the preceding capture through the end of the first
qualifying one, rounded to milliseconds. Both 35% and 65% gave the
same crossings as 50% on all six openings. These intervals describe
the hidden Qt panel when polled. Desktop presentation, physical panel
scanout, camera sampling and a network remote would add different
delays.

### IRQ 116 during startup

The group 215 graphics driver disables IRQ 116 while initializing
the mixer. On the converter path it can show plane 2 and wait for
source 2 before returning to the code that re-enables interrupts.
The wait has a limit of ten kernel ticks. The interrupt handler
reads the enabled sources at VBlender `+0x0c` and pending sources at
`+0x20`. It can clear source 2 and source 3 separately on one visit.

Four offscreen starts used a passive match for
`wait_for_disp_vsync timed out` on the ARM consoles. Each start
reported it once. The primary had both enables set, the secondary
had both clear, and source 2 had risen five or six times without
a clear at the first sample. Each initialized card had HDMI 1 and
5 connected. The fresh installations used the same inputs at half
speed and no cables at normal speed.

| Card | Speed | Primary flip, ARM s | Unmask, ARM s | CPU ack after unmask | IRQ 116 at message receipt |
| --- | ---: | ---: | ---: | ---: | --- |
| Initialized | 1/2× | 10.5335 | 10.6156 | 16.025 µs | Masked |
| Fresh | 1/2× | 12.6502 | 12.7471 | 20.313 µs | Enabled |
| Initialized | 1× | 24.8335 | 24.9321 | 744.490 µs | Masked |
| Fresh | 1× | 28.6002 | 28.6835 | 14.798 µs | Enabled |

Console delivery and host polling can lag the guest. The ARM
timestamps place the flip before unmask on all four boots. The
message alone cannot pinpoint expiry. More pulses while masked
would still leave the CPU waiting for the guest to unmask the line.

In a later 20.000 s ARM interval at half speed, the initialized
guest acknowledged 1,200 mixer interrupts and cleared each of the
two sources 1,200 times. At normal speed, 1,243 pulses in 20.716 s
gave 1,235 acknowledgments and 1,235 clears of each source. Both
runs used an earlier model that raised the two sources together.

### Mixer interrupt rates

IRQ 116 serves two parts of the mixer. Source 3 belongs to the picture
mixer. Source 2 belongs to the separate menu block at `0xf9500000`,
which the stock driver uses on the M60-D1.

**On the TV.** One M60-D1 was measured on December 22, 2026. The
reading changed nothing but the selected input. A script on the TV read
the kernel's count for this line about every 4.6 ms, with a kernel
time stamp around each reading. Two repeating events were then fitted
to the counts. The fits left at most 0.52% of the interrupts
unexplained.

| TV state | Observed for | Menu layer, source 2 | Picture mixer, source 3 |
| --- | ---: | ---: | ---: |
| HDMI 5, 1080p at 120 Hz | 118 s | 59.9467 Hz | 59.9977 Hz |
| HDMI 1, reported as 3840 × 2160 at 60 Hz | 39 s, twice | 59.9467 Hz | 59.9400 Hz |
| Home without a video | 7 s | 59.9465 Hz | 59.9973 Hz |
| Home with a 24 Hz video | 42 s | 59.9467 Hz | 47.9529 Hz |

The menu layer kept its own rate in every state. A raster of 2200 × 1126
at 148.5 MHz gives 59.9467 Hz, and the stock driver programs those
totals in the emulator. The picture mixer changed with the video and
ran at twice the rate of a 23.976 Hz film. The two events drift past
each other. When they nearly coincide the driver clears both on one
visit, so a plain count is 0.3–0.4% lower than the sum of the rates.
The kernel had counted 119.5 interrupts/s on average since that boot.

On HDMI 5 and on Home without a video the picture mixer ran at neither 60
nor 59.94 Hz. The display processor follows no input there. Its [own
rate](#display-processor-and-panel-clocks) is 59.9977 Hz.

An earlier reading, from December 18, had 5,379 interrupts in 29.97 s
on HDMI 1, about 179.5/s. It did not record the input's format. The owner
confirmed that the source was the device that later sent 1080p at 120 Hz
to HDMI 5.

**In the model.** [Each source has a clock of its own](../hardware/lumo-blend.h).
The menu layer uses the totals at `0xf9541874` and `0xf9541878` with the
pixel clock that bits 2–1 of `0xf500e892` select. The picture mixer uses
the panel's current period. The clock for selector values other than
the one the stock driver uses is assumed to follow the panel's selector
at bits 4–3 of the same register. The phase between the two is not
modeled.

A half-speed boot of the stock image gave these rates. The acknowledged
column counts IRQ 116 at the ARM distributor over 10 to 40 display
seconds.

| Picture on the emulator | Menu layer Hz | Picture mixer Hz | Acknowledged/s | TV in a similar state |
| --- | ---: | ---: | ---: | ---: |
| HDMI 1, 2160p at 59.94 Hz | 59.96 | 59.91 | 119.9 | 119.9 |
| Home with a 23.976 Hz trailer, from its start | 59.91 | 48.01 | 107.9 | 107.95 |
| Home with a 24 Hz trailer | 59.91 | 48.01 | 107.7 | Not measured |
| USB film at 23.976 Hz | 59.93 | 47.98 | 107.7 | 107.95 |
| HDMI 1, 1080p at 120 Hz | 59.99 | 119.98 | 179.7 | 179.5 on December 18 |
| HDMI 1, 1080p at 100 Hz | 59.96 | 99.94 | 159.3 | Not measured |

The earlier model raised both sources together, so the guest took 60
interrupts/s in every state. The rates in the table are counts over a
limited time, so their last digits vary between runs.

At 1080p and 120 Hz the stock firmware programs a 120 Hz panel raster on
HDMI 1. That gives the sum seen on December 18. HDMI 5 enters through the
converter instead, and the picture mixer stays at 59.998 Hz.

### Video timestamps

The M60-D1 display processor compares capture and output times to
adjust vertical timing. The group 215 display firmware reads the
capture stamp at PROC A `+0x64` and output stamps at `+0x68` and
`+0x6c`. It also reads a second set at `0x19a00864` through
`0x19a0086c`. Its software PLL divides 400,000,000 by measured intervals
to calculate rates in Hz. The previous model assumed 100 MHz for these
registers. A 60 Hz source then yielded intervals near 1,666,667 ticks,
which correspond to 240 Hz in the firmware.

The [video counter](../hardware/lumo-clock.h) now advances by two ticks
per five virtual nanoseconds. Each 32-bit stamp wraps after 10.73741824 s.
Subtract stamps modulo 2³². The [receiver](../hardware/lumo-receiver.h)
latches the source edge. The [panel](../hardware/lumo-panel.h) latches
the output boundary, even if the host services both at once. Changing
the scale leaves edge times, interrupt masks, CPU timers and watchdog
intervals unchanged.

The comparisons in this section predate independent processor and
panel clocks. Matched offscreen runs of the initialized HDMI 1 card at half speed
changed only the display and AV engine binary. At about 40 C52 seconds
the HDMI 1 source measured 60 Hz in both. Applying the firmware's
calculation to the intervals stored by the running display processor
gave 240 Hz for capture and output in the control and 60 Hz for both
with the correction. Both previews reproduced every source chart pixel.

With the corrected scale, a virtual remote command every 22 controller
seconds selected HDMI 1, HDMI 5, Menu, Down, Exit, HDMI 1 and HDMI 5.
The complete chart matched on HDMI 5 before Menu (80.697 s), after
Exit (133.511 s) and on the return visit (188.535 s). Picture and
Audio were highlighted in turn, and the intervening HDMI 1 chart
matched at 167.694 s. This used a [post-setup card](#stock-hdmi-and-menu-comparison).

Another pair of starts kept HDMI 1 connected and changed its 1080p
RGB rate. The table applies the same stock calculation to input and
output intervals in each run, rounded to two decimals. The source
counts come from the receiver's independent edge report.

| Source Hz | Previous input Hz | Previous output Hz | Corrected input Hz | Corrected output Hz |
| ---: | ---: | ---: | ---: | ---: |
| 60 | 240 | 240 | 60 | 60 |
| 50 | 200 | 240 | 50 | 60 |
| 59.94 | 239.76 | 240 | 59.94 | 60 |
| 24 | 96 | 240 | 24 | 60 |

With the correction the full chart matched after each rate change
and on return to 60 Hz. In the earlier model the first change to 50 Hz
at 45.002 C52 seconds had a timing read with no new cover command.
The main input did not regain a picture before the next change.
Repeating the switch at 65 s restored the full chart at 69.125 s on
the earlier model and 69.560 s on the corrected model. Both repeats
had a new blank and clear. This leaves the missed retune unexplained.
These comparisons cannot establish how the physical panel repeats or
drops pictures.

The display processor's software PLL uses bits 6–0 of `0x1500e87b`
and bits 4–3 of `0x1500e892`. For the observed first field of 98, it
uses 594 MHz for selector 0, 297 MHz for 1 and 148.5 MHz for 2 and 3.
The viewer reads the host mirror twice and omits the reference for
other families or unstable readings.

On the prepared HDMI card at half speed the 3840 × 2160 mixer area
first appeared with selector 0. The selector changed to 2 at 7.507
C52 seconds. The mixer totals changed from 4640 × 2200 to 2200 × 1125
at 7.636 s, with a 1920 × 1080 active area. The display processor
can change its panel totals again while those four mixer words stay
fixed. Combining the mixer dimensions and the PLL setting alone cannot
establish panel refresh.

Repeating the HDMI 1 sequence with [full-sector reads](#full-sector-emmc-transfers)
showed a panel total of 2208 × 1121 while the mixer still had its 4K
area. The PLL base changed to 148.5 MHz at 4.851 C52 seconds. The
panel total changed to 2208 × 1103 at 4.870 s and the mixer switched to
1080p at 4.980 s. The panel then passed through 1125 and 1117 lines.
The table gives the settled register values after each switch and the
first full chart match on that visit. The mixer stayed at 2200 × 1125.

| HDMI 1 source | Panel total | First full match, C52 seconds |
| --- | --- | ---: |
| 60 Hz | 2208 × 1110 | 16.355 |
| 50 Hz | 2208 × 1335 | 49.459 |
| 59.94 Hz | 2208 × 1110 | 79.537 |
| 24 Hz | 2208 × 1391 | 109.506 |
| 60 Hz | 2208 × 1110 | 140.613 |

In a separate experiment, the display engine divided 148.5 MHz by
the two panel totals, leaving the mixer clock unchanged. From the
guest's stored intervals the output measured 60.5905, 50.3786,
60.5905, 48.3504 and 60.5905 Hz in the same order. All five chart
comparisons still passed. This experiment tied the processor output
and panel input and output to the same edge. It could not distinguish
59.94 and 60 Hz at the output or establish how the display adjusts its
clock.

### Display processor and panel clocks

The display processor has two rasters, each with a pixel clock and totals
of its own. Processor A reads the captured picture and scales it. The panel
raster sends the result to the panel converter. HDMI 5 joins in that
converter, behind both of them.

The group 215 display program handles a captured field on interrupt 33. The
processor A output handler and the panel input handler run together. They
read the output stamps at processor A `+0x68` and `+0x6c` and the input stamp
at `0x19a00864`. The panel output handler reads `0x19a00868` and
`0x19a0086c`. Moving just the processor A events on interrupt 27 in a
private test moved both the processor output and panel input counters.
The panel output counter continued to follow interrupt 35.

**What the program does.** This was read from the stock display program and
the register tables that it loads.

- `+0x70` holds the whole lines of a raster in one period of what feeds it.
  That is the captured picture for processor A and one frame of processor A
  for the panel.
- At each frame the program compares processor A's count with
  [two limits](#interlaced-line-limits). A count between them becomes the
  next total, corrected by the difference of the time stamps. With any other
  count, or an input above 120.1 Hz, the total is 2,340 rows or the nearest
  limit.
- It follows only a signal that it has accepted. Before a change of source it
  sets 2,341 rows once and stops following. After the loss of a signal the
  last total stays. The picture on HDMI 5 never reaches processor A, so the
  total stays at 2,341 there.
- The panel follows processor A in the same way at all times.

**Processor A's clock** is 309 MHz. The program computes the limits from
309,000,000 clocks per second. On a TV the picture mixer [ran at
59.9977 Hz](#mixer-interrupt-rates) on HDMI 5 and at 59.9973 Hz on Home
without a video. 2,200 × 2,341 at 309 MHz gives 59.9977 Hz. A panel with a
fixed total could only run at 59.996 or 60.049 Hz, so it does follow
processor A there. Earlier models used 300 MHz, a number that the program
keeps in another variable. The same raster would then run at 58.25 Hz.

These are the resulting rates of both rasters.

| Input | Count | Limits | Processor A rows | Rate |
| --- | ---: | ---: | --- | ---: |
| 1080i60 and 480i60 | 2,340 | 2,289–2,487 | Follow the count | 60.000 Hz |
| 1080i59.94 and 480i59.94 | 2,343 | 2,289–2,487 | Follow the count | 59.940 Hz |
| 1080i50 and 576i50 | 2,809 | 2,748–2,985 | Follow the count | 50.000 Hz |
| [PC timings](#pc-timings-near-60-hz) at 70, 72 and 75 Hz | 2,004, 1,945 and 1,872 | 2,230–2,487 | 2,340 | 60.023 Hz |
| HDMI 5 or no input | Not used | – | 2,341 | 59.998 Hz |

Only the last row has been measured on a TV. The others follow from the
program. The interlaced rows assume that the TV counts by fields. The program
sets the limits for the field rate, and it divides the time between two fields
by the count to get the length of a line. A count by frames would fit neither.
A TV that counted that way would run at 60.023 Hz with 1080i59.94.

**In the model.** The [M60-D1 model](../hardware/lumo-panel.h) runs both
rasters at the totals that the guest programs, with or without an input. It
supplies the counts and the time stamps, and the guest does the rest. A
[test](../tests/sx7a_follow.c) closes the loop with a small stand-in for the
display program and checks every rate in the table. The panel's clock comes
from the three settings that the stock firmware uses.

| Panel columns | Pixel clock | Used by the firmware for |
| ---: | ---: | --- |
| 2,208 | 148.5 MHz | Inputs of up to 1080p at 60 Hz, and films from USB |
| 2,208 | 297 MHz | 1080p at 100 and 120 Hz |
| 4,400 | 594 MHz | 2160p inputs and the videos on SmartCast Home |

The two bytes at bits 8–23 of each raster's `+0x14` encode the input and
output counts minus one. The guest can request one or two panel frames
for each processor frame. The ratio alone does not determine the output
rates. The model takes them from the programmed totals, including changes of
a single line.

The [scheduler](../hardware/lumo-clock.h) carries fractions of a nanosecond
across changes. A rate change leaves the pending deadline in place and takes
effect from that edge. A late host callback counts any further elapsed frames
at the new rate and posts one event for the latest edge. The picture mixer on
the ARM side [runs at the panel's rate](#mixer-interrupt-rates).

Until the guest has set up processor A, both rasters share one 60 Hz clock. A
panel total that does not belong to the selected clock counts as 60 Hz until
the guest has changed both. The model does not establish physical phase
alignment or how the panel converter repeats pictures.

The trials below used earlier models, which counted processor A's lines at
300 MHz. Their counts and rows are 3% lower than now. The rates of progressive
inputs still hold, because the guest trims its totals to the input.

An offscreen group 215 trial used the initialized HDMI 1 card at
half speed. After 36 C52 seconds the source stepped through eight
1080p RGB rate changes, 16 seconds apart. **Processor A** is the
mean programmed frequency sampled every half second over the last
seven seconds of each visit. **Panel** uses the change in serviced
frame counts over the same samples, divided by the elapsed display
time in milliseconds and scaled to Hz. Timing resolution and line
adjustments can affect the last digits. The last column gives the
first complete pixel match in a stable preview on that visit.

| Input Hz | Processor A Hz | Panel Hz | Chart match, C52 s |
| ---: | ---: | ---: | ---: |
| 60 | 60.000 | 60.000 | 18.270 |
| 30 | 30.002 | 60.006 | 40.499 |
| 29.97 | 29.970 | 59.939 | 56.426 |
| 25 | 25.002 | 50.008 | 72.564 |
| 23.976 | 23.976 | 47.954 | 89.044 |
| 24 | 23.999 | 47.998 | 103.706 |
| 50 | 50.000 | 50.000 | 120.062 |
| 59.94 | 59.940 | 59.939 | 136.106 |
| 60 | 60.000 | 60.003 | 150.336 |

At 173.863 C52 seconds the application had sent 30 watchdog requests.
Neither the mixer nor the panel recorded a skipped boundary. This
trial used the original ARM wakeup behavior.

With [ARM event wakeups](#arm-event-wakeups) coalesced, a second
half-speed start stepped through 60, 50, 59.94, 24 and 60 Hz. The
panel counted 60.003, 50.000, 59.942, 47.996 and 60.003 Hz respectively.
Every chart matched. The mixer serviced 6,145 boundaries and the panel
5,797, with no skips recorded by either counter. By 102.855 C52 seconds
the controller had received 17 application requests.

Repeating all nine visits with the combined changes and the late
callback correction reproduced the complete chart each time. The
23.976 and 24 Hz inputs gave 47.953 and 47.996 Hz at the modeled panel.
By 174.842 C52 seconds the controller had received 30 application
requests. The panel serviced 9,763 boundaries with no skips and the
ARM mixer serviced 10,456 with two skips.

Two further half-speed runs switched HDMI 1 from 1080p60 to three
720p timings, two 1080i timings and then 1080p50 and 1080p60. The
first run used the shared clock below 1080p. The second tried both
programmed clocks for every input. Each visit after the initial 43
seconds lasted about 19 seconds. These readings use the last seven
seconds of each 720p visit.

| Input | Previous panel Hz | Processor A Hz | New panel Hz |
| --- | ---: | ---: | ---: |
| 720p60 | 59.997 | 59.998 | 59.997 |
| 720p59.94 | 60.000 | 59.940 | 59.946 |
| 720p50 | 60.000 | 50.001 | 50.000 |

For 1080i60 and 1080i59.94, processor A stayed at 2,200 × 2,340,
equivalent to 58.275 Hz at 300 MHz. The panel measured 59.189 and
59.190 Hz in the second run. The guest did not trim processor A to
either field rate, because the count at 300 MHz [lies below its
minimum](#interlaced-line-limits). All eight chart visits matched in
each run. A static image alone cannot establish field order or output
cadence.

### Decoded video, 2160p and 120 Hz

A film from the video decoder reaches the display processor on the same
capture input as HDMI. The display firmware then programs both rasters
for the film's rate. Its raster on the decoder's side was 5486 × 1129 at
148.5 MHz, 23.976 Hz. The model used to ignore that input. It fed back
zero lines, so the guest's processor total wandered between 5,576 and
8,160 rows and the panel stayed at 60 Hz. With the decoder's edges as
capture the same USB film settled at 5,687 rows and 1,402–1,403 panel
lines, 47.952 Hz. At 309 MHz the guest settles at 5,858 rows, 23.977 Hz. A
1080i film gives 2,343 rows, one field at a time at 59.947 Hz.

HDMI 1 then stepped through more formats in the same stock guest, at half
speed. These are the rasters that the firmware programs first, before it
trims them, and the limits it writes for the measured line counts.

| Input | Panel raster | Clock | Panel frames per picture | Processor limits | Panel limits |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1080p at 60 Hz | 2208 × 1121 | 148.5 MHz | 1 | 2,230–2,487 | 1,100–1,140 |
| 1080p at 100 Hz | 2208 × 1339 | 297 MHz | 1 | 1,339–1,492 | 1,274–1,436 |
| 1080p at 120 Hz | 2208 × 1111 | 297 MHz | 1 | 1,115–1,243 | 1,071–1,184 |
| 2160p at 60 and 59.94 Hz | 4400 × 2234 | 594 MHz | 1 | 2,230–2,487 | 2,216–2,284 |
| 2160p at 50 Hz | 4400 × 2683 | 594 MHz | 1 | 2,677–2,985 | 2,659–2,740 |
| 2160p at 30 Hz | 4400 × 2234 | 594 MHz | 2 | 4,460–4,975 | 4,432–4,568 |
| 2160p at 24 and 23.976 Hz | 4400 × 2796 | 594 MHz | 2 | 5,576–6,219 | 5,540–5,710 |

The 4,096-pixel formats use the same rasters as their 3,840-pixel
counterparts, and the PC timings at 100 and 120 Hz the same as 1080p.
The model rejected the 4,400-column raster and the 297 MHz clock before,
and kept those pictures at 60 Hz. The panel now ran within 0.01 Hz of the
input, or of twice the input, on each of these formats. Every chart
picture matched and no interrupt was skipped or merged.

### Phase step when a film starts

The display firmware places the processor's output at 15/16 of the input
period. For a new input it gets there in one step. It writes a processor
total of one to two normal frames, for a single frame, and then returns to
the normal total. Its calculation allows for two frames at the old length
before the long one. That fits a total that takes effect at the next frame,
as it does in the model. All later corrections stay within three rows of the
normal total at 60 Hz and within six during a film.

The film's long frame can have 12,400 rows. The model refused more than
6,300. It stopped the processor's clock, reported zero lines and started
again at a capture edge. The guest answered with its lowest total, 5,576
rows, and then had to creep into phase. Inputs at 50 and 60 Hz were not
affected. The same USB film, at half speed:

| Start of the film | Before | Now |
| --- | ---: | ---: |
| Long frame | Refused | 9,017 rows |
| Phase error after it | Up to 5,111 rows | 3 rows |
| In phase after the new raster | 22.5 s | About 0.5 s |
| Panel until then | 47.99 Hz | 47.95 Hz |

The recording of Home [on the TV](#mixer-interrupt-rates) began about 11 s
after Home was selected. Its picture mixer already ran at 47.95 Hz in the
first three seconds. On the emulated Home the processor was in phase at the
first reading of two trailers. The panel followed within a few seconds and
then ran at 48.000 Hz for the 24 Hz trailer and at 47.952 Hz for the
23.976 Hz one.

### PC timings near 60 Hz

The main HDMI receiver can distinguish the 25.175 and 25.2 MHz
versions of VIC 1. For the two DMT modes below, both AVI video
codes are zero. The receiver supplies measured horizontal and
vertical totals separately.

Two prepared HDMI 1 boots at half speed covered all four PC timings
in the order shown. The earlier model used its shared clock for each
of them. A comparison build used the independent clocks and sampled
the receiver and [line limits](#interlaced-line-limits). Across 200
consecutive comparisons per PC mode the driver accepted every count
within the same range of 2,230 to 2,487. The table uses the last
seven seconds of each visit, 19 seconds long on the earlier build
and 14 seconds on the comparison build. That build counted at 300 MHz.
At 309 MHz the four counts are 2,343, 2,340, 2,328 and 2,340.

| HDMI 1 input | Timing | Processor input lines | Earlier panel Hz | Comparison panel Hz |
| --- | --- | ---: | ---: | ---: |
| 640 × 480 at 59.9405 Hz | VIC 1 | 2,274 | 60.000 | 59.937 |
| 640 × 480 at 60 Hz | VIC 1 | 2,272 | 59.997 | 60.000 |
| 800 × 600 at 60.3165 Hz | DMT 09 | 2,260 | 59.997 | 60.322 |
| 1024 × 768 at 60.0038 Hz | DMT 10 | 2,272 | 60.000 | 60.006 |

All four visits on each build matched the 4∶3 chart and side bars.
The largest difference is at 800 × 600. That input's measured
frequency differs from 60 Hz by more than two whole frames over
the sampling interval. At 1024 × 768 the interval is too short to
resolve the difference by counting frames.

At the five PC timings from 70 to 75 Hz the guest keeps the same range,
because the display program treats every rate from 67 to 90 Hz like 60 Hz.
These inputs give only 1,872 to 2,004 lines at 309 MHz, so the guest does
not follow them. It falls back to 2,340 rows, and both rasters run at
[60.023 Hz](#display-processor-and-panel-clocks). A stock guest does so at 72
and 75 Hz. It has not been measured on a TV. The two PC timings at 100 and
120 Hz have a [panel setting of their own](#decoded-video-2160p-and-120-hz).

**Recheck with the regular engines.** A later half-speed boot of the
prepared HDMI 1 card used the regular engines of that time, which
counted at 300 MHz too.
From 43 C52 seconds HDMI 1 changed every 19 seconds through source
codes 1, 257, 137, 144, 2, 258, 3, 259, 17, 18 and 16. Bit 8 selects
the alternate clock. In the last seven seconds of every visit, all
seven samples matched an independent copy of the chart generator in
the viewer's native picture. The composed 1920 × 1080 frame, side bars
included, matched a chart-only reference wherever both guest layers
were transparent. No visit showed a guest pixel or a converter fill.
Neither the mixer nor the panel skipped a boundary on any visit.

The rates below are the programmed values at the end of each visit,
not averages. A single sample can differ by one line from the trimmed
mean. One line of 1,125 is about 0.053 Hz.

| Source code | HDMI 1 input | Processor A Hz | Panel Hz |
| ---: | --- | ---: | ---: |
| 1 | 640 × 480 at 59.94 Hz | 59.940 | 59.942 |
| 257 | 640 × 480 at 60 Hz | 59.993 | 60.049 |
| 137 | 800 × 600 at 60.317 Hz | 60.311 | 60.319 |
| 144 | 1024 × 768 at 60.004 Hz | 60.019 | 59.996 |
| 2 | 720 × 480 at 59.94 Hz | 59.940 | 59.942 |
| 258 | 720 × 480 at 60 Hz | 59.993 | 60.049 |
| 3 | 720 × 480 at 59.94 Hz | 59.940 | 59.889 |
| 259 | 720 × 480 at 60 Hz | 59.993 | 60.049 |
| 17 | 720 × 576 at 50 Hz | 49.987 | 49.967 |
| 18 | 720 × 576 at 50 Hz | 49.987 | 49.967 |
| 16 | 1920 × 1080 at 60 Hz | 59.993 | 59.942 |

The same boot then repeated the [moving chart sequence](#stock-hdmi-and-menu-comparison)
with motion on both inputs. HDMI 1, HDMI 5, Menu, Down, Exit, long
Mute, Exit, HDMI 1, HDMI 5 and motion off were each sampled seven
times. Every sample on a visible input matched the moving reference
under transparent guest pixels. Menu and Down left 689,040 guest pixels
over the picture. Exit cleared them. Long Mute blanked the whole panel
and Exit restored the chart. At 424.064 C52 seconds the mixer had
serviced 25,411 boundaries and the panel 25,037, without a skip. The
card and checkpoint digests were unchanged afterward.

### Standard definition input changes

A half-speed run with the initialized card kept a cable on HDMI 1.
After 43 C52 seconds at 1080p60 the source changed every 19 seconds.
The 480p visits covered 4∶3 at 59.94 and 60 Hz and widescreen at
59.94 Hz. The two 576p50 visits also changed aspect. Next came 480i at
59.94 and 60 fields/s, 576i50 and a return to 1080p60. The observer
compared every pixel with the 1,920 × 1,080 reference, including the
240-pixel side bars for 4∶3. The earlier model used the shared 60 Hz clock
on all eight standard definition visits.

Nine of ten visits matched. On the transition from widescreen 576p50
to 480i59.94 at 138.005 C52 seconds, the receiver locked and the guest
read the new dimensions, clock and AVI packet. The converter remained
on the main input with a clear cover. Its video blank command count
stayed at 12 through 154.454 s. The model [waited for another clear](HARDWARE.md#hdmi-checks).
At 157.001 s the source switched to 480i60. The command count rose to
13 for black and 14 for clear. The chart matched at 161.437 s. By
216.006 s the controller had received 39 application requests and
neither display counter had recorded a skip.

A comparison build used the two programmed clocks for all eight SD
visits. It counted reads of the timing registers without changing the
guest. On each progressive visit the guest read processor A `+0x70`
about twice per processor frame and the corresponding panel word
once. The input line counts settled at 2,275 for 59.94 Hz, 2,272 for
60 Hz and 2,727 for 50 Hz. The last seven seconds of each visit gave
the following rates.

| HDMI 1 input | VIC | Previous panel Hz | Processor A Hz | New panel Hz |
| --- | ---: | ---: | ---: | ---: |
| 480p59.94 | 2 | 60.000 | 59.940 | 59.938 |
| 480p60 | 2 | 60.000 | 60.000 | 59.994 |
| 480p59.94 widescreen | 3 | 59.997 | 59.940 | 59.946 |
| 576p50 | 17 | 60.000 | 50.000 | 50.000 |
| 576p50 widescreen | 18 | 60.006 | 50.001 | 50.000 |

The same build also tried 1080i60, 1080i59.94 and 720p50 before
returning to 1080p60. All thirteen chart visits matched on that run.
However, processor A stayed at 58.275 Hz on both 480i and both 1080i
visits and 49.623 Hz on 576i50. In the steady samples only the
interlaced visits had a read of processor A `+0x40` per frame. Only
the progressive ones had a read of capture `+0x404` per frame. That build
counted at 300 MHz, which [leaves interlaced inputs below their
minimum](#interlaced-line-limits).

A subsequent half-speed test kept the progressive clocks and counted
receiver status reads during loss of lock. Starting at 1080p60, the
source alternated between widescreen 576p50 and 480i59.94 seven times,
then returned to 1080p60. Changes were 13 C52 seconds apart. On nine
changes the source selected the next timing directly. On six it held
the cable at 5 V without a clock for an extra 65–126 ms before the
next timing. The driver read unlocked status 1–4 times on the direct
changes and 6–14 times on the longer breaks. Each change brought a
new black command, a clear command and a matching chart. At 239.004
C52 seconds the controller had received 42 application requests with
no mixer or panel skips. The earlier failure had no count of status
reads during loss of lock. These repeats cannot establish whether the
driver missed a break on that visit.

**Interlaced timing register.** Another half-speed run counted writes
to processor A `+0x40`. Its high half was 2,340 after one write by
1.005 C52 seconds, before HDMI lock. That was the only write across
ten timing changes. All three 576i50 visits settled at 2,748 processor
rows and 1,335 panel lines. Both 1080i60 visits, 1080i59.94 and
480i59.94 settled at 2,340 rows and 1,110 panel lines. The guest read
`+0x40` about 60 times/s on all seven interlaced visits, including
those with a 50 Hz input. It did not read it in the steady samples
on 576p50, 720p50 or 1080p60. The register value alone cannot give
the current input rate. Every chart matched, with no skipped mixer
or panel boundaries in 174 C52 seconds. This model still ran both rasters
at a shared 60 Hz on the seven interlaced visits and reported a count of
zero.

### Interlaced line limits

The processor A output handler copies bits 19–0 of `+0x70` into its
line count. It compares that count with the low halves of `+0x34`
(maximum) and `+0x38` (minimum). Outside the interval it reads the
fixed count at `+0x40`.

**Where the limits come from.** The display program divides 309,000,000 by
2,199, the low half of processor A `+0x08`, and by the input's nominal rate.
The maximum is 1/16 above the result. The minimum is 1/21 below it, or 1/45
for an interlaced input. This gives every limit that a stock guest has
written in the runs below and with [other formats](#decoded-video-2160p-and-120-hz).

| Nominal rate | Lines | Minimum | Minimum, interlaced | Maximum |
| ---: | ---: | ---: | ---: | ---: |
| 24 Hz | 5,854 | 5,576 | – | 6,219 |
| 30 Hz | 4,683 | 4,460 | – | 4,975 |
| 50 Hz | 2,810 | 2,677 | 2,748 | 2,985 |
| 60 Hz | 2,341 | 2,230 | 2,289 | 2,487 |
| 100 Hz | 1,405 | 1,339 | – | 1,492 |
| 120 Hz | 1,170 | 1,115 | – | 1,243 |

**Counts at 309 MHz.** The model counts the lines of one field at the same
clock: 2,340 for 60 fields/s, 2,343 for 59.94 and 2,809 for 50. All lie
within the interlaced limits, so the guest follows these inputs as it follows
progressive ones. It programs 2,341, 2,343 and 2,809 rows. None of the three
was measured on a TV.

**Earlier runs at 300 MHz.** With a shared clock, the driver compared zero on
interlaced inputs. The next table shows a separate half-speed test that used
the programmed clocks for those inputs too, with a line count at 300 MHz. In
a temporary engine the observer recorded the count at the comparison, the two
limits and whether the next read of `+0x40` preceded the next comparison.
Each row covers 200 consecutive comparisons after the switch settled. The two
50 Hz inputs received exactly the same count.

| HDMI 1 input | Count | Minimum | Maximum | Followed by fallback | Programmed rows |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1080p60 | 2,272 | 2,230 | 2,487 | 0 | 2,272–2,273 |
| 1080i60 | 2,272 | 2,289 | 2,487 | 200 | 2,340 |
| 576i50 | 2,727 | 2,748 | 2,985 | 200 | 2,748 |
| 576p50 | 2,727 | 2,677 | 2,985 | 0 | 2,727–2,728 |
| 480i59.94 | 2,275 | 2,289 | 2,487 | 200 | 2,340 |
| 1080i59.94 | 2,275 | 2,289 | 2,487 | 200 | 2,340 |

The interlaced counts were 14 to 21 lines below the guest's minimum. At
576i50 the guest programmed the minimum despite reading 2,340. Repeating
576i50 after 576p50 gave the same result. Every visit, including the return
to 1080p60, matched the full chart. At 159 C52 seconds the application had
sent 28 watchdog requests. Neither the panel nor the mixer had skipped a
frame. The progressive counts were just as low, but the wider limits
accepted them. This run also shows what the guest does with a count outside
the limits, as at [70 to 75 Hz](#pc-timings-near-60-hz).

**Register changes during a mode change.** A normal-speed boot of the
prepared HDMI 1 card used the regular model of that time. A host observer read
processor A `+0x34`, `+0x38`, `+0x40` and `+0x70` about every 0.5 ms
for each 19-second visit. The table counts changes between consecutive
reads. The low halves of `+0x34` and `+0x38` changed at most once per
visit, at the mode change. The upper half of `+0x38` changed often.
`+0x70` stayed zero on every interlaced visit and the high half of
`+0x40` stayed 2,340.

| HDMI 1 input | Final minimum | Final maximum | Low half changes, `+0x34`/`+0x38` | Upper `+0x38` changes | `+0x70` count |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1080p60 | 2,230 | 2,487 | 0/0 | 0 | 2,272 |
| 1080i60 | 2,289 | 2,487 | 0/1 | 1,066 | 0 |
| 1080i59.94 | 2,289 | 2,487 | 0/0 | 1,086 | 0 |
| 576i50 | 2,748 | 2,985 | 1/1 | 1,071 | 0 |
| 576p50 | 2,677 | 2,985 | 0/1 | 93 | 2,727 |
| 480i59.94 | 2,289 | 2,487 | 1/1 | 1,078 | 0 |
| 480i60 | 2,289 | 2,487 | 0/0 | 1,091 | 0 |
| 1080p60 | 2,230 | 2,487 | 0/1 | 212 | 2,272 |

The guest writes the interlaced minimum once when the mode changes.
It does not rewrite the low half while the fields arrive. Every visit
matched the chart with no skip. Processor A reported no programmed
rate on the interlaced inputs. The panel stayed near 60 Hz, including
at 576i50.

### HDMI 5 and the background receiver

The panel converter selects the main chip with `FrcSetMPSource` 5
and its own HDMI receiver with 6. The receiver of HDMI 1 to 4 can stay
locked behind HDMI 5. The converter switches its own off when it shows the
main chip. On the initialized HDMI 1 card at half speed, the desktop
matched the 1080p chart on every visit to HDMI 5. With both cables
connected, the display processor reported 58.250 Hz and counted
about 59.2 panel edges per second on HDMI 5. Changing the converter
input between 24, 50 and 60 Hz left these rates almost unchanged.

The next run unplugged and reconnected HDMI 1 during HDMI 5 playback.
Processor A stayed at 2,200 × 2,341. The model had used the **unselected**
receiver's capture interval for the line count at processor A `+0x70`.
It switched to the shared clock on unplug. The panel's vertical total
varied from 1,130 to 1,139 with the background receiver locked, and
settled at 1,110 without it. The following readings used a continuous
50 Hz source on HDMI 5. Each rate uses the last seven seconds of a visit.

| Routed picture | HDMI 1 | Processor A input lines | Panel edges/s |
| --- | --- | ---: | ---: |
| HDMI 5 | Unplugged | 0 | 60.000 |
| HDMI 5 | 24 Hz | 5,681 | 59.207 |
| HDMI 5 | Unplugged | 0 | 60.003 |
| HDMI 5 | 50 Hz | 2,727 | 59.198 |
| HDMI 1 | 50 Hz | 2,727 | 50.000 |
| HDMI 5 | 50 Hz | 2,727 | 59.189 |
| HDMI 5 | Unplugged | 0 | 60.000 |

Processor A kept its total whatever the count was, so the guest does not
follow the main receiver on this route. The panel tried to follow processor
A. At 58.250 Hz that takes 1,155 lines, but the guest [allows it at most
1,140](#decoded-video-2160p-and-120-hz).

The next model used a fixed 60 Hz output clock on route 6. In a repeat of the
cable sequence, every HDMI 5 visit had zero upstream line counts on the main
display processor and panel, with a panel total of 2,208 × 1,110. The panel
counted 59.994–60.006 edges per second on HDMI 5 even as HDMI 1 locked at
24 Hz and 50 Hz. Selecting HDMI 1 again restored the processor input count of
2,727 and 50.000 panel edges per second. All twelve visits reproduced every
chart pixel. At 259.870 C52 seconds the controller had received 49 application
requests. The mixer serviced 15,567 edges and the panel 15,406, with no skips
on either.

Both runs counted processor A's lines at 300 MHz. At 309 MHz its 2,200 × 2,341
give 59.998 Hz, the rate [measured on a TV](#mixer-interrupt-rates) with a
1080p source at 120 Hz on HDMI 5. The panel needs 1,121 lines to follow. The
[display model](../hardware/lumo-panel.h) therefore no longer depends on the
route. Its count goes on describing the main receiver, and the converter
reports the rate of its own input. No source with another rate was measured
on HDMI 5.

## CPU clocks

### Keeping the processors together

Under contention the three QEMU clocks could advance while the C52
process fell behind. In one fresh control limited to four logical CPUs,
the mixer reached 82.983 s while the controller reached 44.495 s.
This comparison used a temporary C52 build with link-time optimization
and independent QEMU clocks.
Those clocks have different origins. Over the last 77.977 host seconds
of that run, the mixer advanced 77.983 s and the C52 advanced 42.050 s.
The test ended before the controller's 40-second interval had elapsed.

The [controller](../hardware/lumo-8052.h) now publishes its pacing
deadline at each batch. [QEMU](../hardware/sx7a-clock.patch) advances
on its own monotonic clock until it would run more than 2 guest ms
beyond the published deadline. ARM mirrors the deadline for both media
engines on the existing host video page. Each VM keeps its own origin
and waits for a fresh reference after pause. Without a reference,
QEMU continues at the selected rate.

If a batch is more than 8 guest ms late, the board moves its schedule
forward on the host clock, leaving 2 ms to catch up. No controller
instructions or watchdog ticks are removed. The thresholds are simulator
choices that leave room for instruction batches and mailbox polling.
The [board monitor](HARDWARE.md#reading-the-bench) reports the cumulative
adjustment separately from any single late batch.

For a controlled comparison, a temporary build delayed the C52 process
for 2.15 host seconds at 8 C52 seconds. Only the host simulator waited.
The same fresh guest and HDMI 1, 2 and 5 inputs were used throughout.
During 19 consecutive samples spanning about two host seconds at half
speed, the earlier mixer advanced 1.017 s and the panel 1.000 s.
Limiting their lead kept both timestamps fixed. With unrestricted
catch-up, a half-speed run skipped 10 mixer and nine panel frames.
A normal-speed trial under load reset at 61.554 C52 seconds before
the first application request. Host load varied across these trials.

With the limit on catch-up, each of three new runs held the mixer and
panel steady during the stall, then resumed with no skipped frames.

| Speed | Host seconds | C52 seconds | First 25 s request | Requests | Mixer frames | Panel frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1/2× | 100.080 | 48.463 | 32.614 | 4 | 2,876 | 2,865 |
| 1× | 57.085 | 50.054 | 29.606 | 5 | 2,965 | 2,943 |
| 1/2× repeat | 98.547 | 48.006 | 21.989 | 6 | 2,855 | 2,828 |

The 1× run advanced about 45 guest seconds during the final 50.4
host seconds. All three clocks advanced within 18 ms of one another
over that interval, at the resolution of the sampled frame reports.
The board can still miss a watchdog request if the ARM executes too
little work per guest second. The stall was confined to disposable
comparison builds.

A half-speed repeat with the board delay counter measured 1.074 s
peak lag and 1.072 s board delay. The difference is the two
milliseconds left for catch-up. From 16.433 to 18.433 host seconds
the C52 stayed at 8.000 s, the mixer at 8.116 s and the panel at
7.683 s. By 48.001 C52 seconds the guest had sent six application
requests. The mixer had serviced 2,854 boundaries and the panel
2,825, with zero skips on either.

Three fresh boots used the same clocks without a deliberate stall.
The first used all 32 logical CPUs. The next two limited the emulator
and observer to four. Each used HDMI 1, 2 and 5 and the original
services. **First 25 s** is the controller time of the first
application watchdog request. For the last three columns the observer
sampled every 100 host ms, starting after five C52 seconds. Those
columns use elapsed time between the first and last such samples.

| CPUs and speed | Peak lag | Board delay | First 25 s | C52 elapsed | Mixer elapsed | Panel elapsed |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 32 at 1× | 8 ms | 102 ms | 31.713 s | 47.500 s | 47.500 s | 47.499 s |
| 4 at 1× | 11 ms | 266 ms | 40.169 s | 55.891 s | 55.884 s | 55.886 s |
| 4 at 1/2× | 8 ms | 18 ms | 18.777 s | 42.924 s | 42.933 s | 42.911 s |

All three boots reached at least five application requests without a
reset, skipped mixer frame or skipped panel frame. All four main HDMI
profiles were valid. Each boot requested a local API restart and none
showed the language page. Host scheduling can vary between boots.

**A remaining startup failure.** Under heavier contention a four-CPU
run recorded 54.466 s of board delay even though the single worst
batch was only 33 ms late. Across 109.322 host seconds, the C52, mixer
and panel advanced 59.653, 59.650 and 59.652 s respectively. The first
40-second request arrived at 24.423 C52 seconds and the controller
asserted reset at 64.685 s without an application request. The clocks
stayed aligned through most of the wait. Alignment cannot guarantee
that the application reaches the watchdog before the deadline.

### ARM work before the watchdog deadline

A temporary build counted instructions in each translated block as the
ARM core entered it. An exception can end execution partway through a
block. The totals therefore estimate work, including repeated waits.
The counter itself costs host CPU time. It also counted event helper
calls separately. In the [generated HDMI test](BUILD.md#firmware-free-boot-check)
all four cores completed 256 handshakes each. The temporary build
recorded the expected 2,048 `SEV` calls and 1,281 remote wake requests.

Three fresh stock cards used the original services and the same HDMI
1, 2 and 5 charts. Each row starts with the first 40-second request.
It ends with the first 25-second request or the controller reset.
Request and reset times are C52 seconds. **ARM CPU** sums the host
CPU time of the ARM process across its threads. **Instructions** sums
all four cores. **Wake requests** counts the first pending event on
each remote core. It cannot say whether the target was asleep.

| Host CPUs and speed | First 40 s | First 25 s or reset | ARM CPU | Instructions | SEV calls | Wake requests |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 32 at 1× | 11.615 | 50.678 | 98.7 s | 11.05 billion | 14.74 million | 18.7 thousand |
| 4 at 1× | 23.926 | Reset at 63.640 | 97.5 s | 16.84 billion | 14.15 million | 18.2 thousand |
| 4 at 1/2× | 22.543 | 57.195 | 92.6 s | 13.15 billion | 14.12 million | 24.0 thousand |

The observer read the counters at changes of stage and every 440
C52 ms. The ARM process published them on mixer boundaries. The
last usable sample before reset was at 63.617 s. That boot entered
more instructions than either successful start. In the half-speed
run one core accounted for 7.89 billion of the 13.15 billion.
The totals alone cannot locate a delay or establish useful progress.

All three guests announced setup and recorded waits for the local API.
The two surviving starts each reached five application requests. The
half-speed run skipped one mixer boundary during the initial mask.
Neither surviving run skipped a panel boundary or showed a language
page. During 110.509 host seconds of the failed boot the controller,
mixer and panel advanced 58.499, 58.500 and 58.494 seconds respectively.

### Device deadlines

The M60-D1 engines check shared mailboxes every 200 µs of guest
time. A known earlier deadline now brings the next check forward.
This covers the ARM mixer, both HDMI receivers, processor A, the
panel, both media timers and I²C completions. A due transfer also
completes before the next access to that master. A short reload or
an already pending timer still coalesces on the regular poll.

Temporary counters measured the delay between each scheduled edge
and the model posting it. Each reading was rounded down to whole
guest microseconds before averaging. The measurements exclude
subsequent guest interrupt handling and desktop drawing. The runs
used RGB inputs on HDMI 1, 2 and 5. The table compares the earlier
polling build with a build scheduling the media events alone.

| Card and speed | Panel µs before → after | Display timer µs | AV timer µs | Panel frames |
| --- | ---: | ---: | ---: | ---: |
| Fresh 1× | 97.0 → 5.9 | 100.9 → 10.7 | 103.2 → 5.4 | 2,837 → 3,101 |
| Fresh 1/4× | 98.2 → 1.2 | 99.3 → 7.5 | 101.2 → 1.4 | 1,161 each |
| Initialized 1/2× | 100.2 → 2.5 | 99.4 → 6.4 | 101.8 → 2.7 | 2,852 each |

The display timer includes the early interval when the pending bit
stayed set. A third build added ARM deadlines and an early check of
the [media scheduler](../hardware/lumo-media-wait.h) after interrupts.
On the initialized card, mean delays fell from 103.4 to 5.4 µs for the
mixer, 98.3 to 3.4 µs for I²C completions and 101.9 to 7.1 µs for
HDMI 5 input. At normal speed, the fraction of mixer boundaries
posted within 10 µs rose from 5% to 91%. Long delays still brought
the mean to 103.7 µs. None of the nine trials recorded a skipped
mixer or panel frame.

After an interrupt wakes a recognized RAM wait, the emulator checks
for a return to the same kind of wait 24 µs after the priority drops
to zero. This is a scheduling choice. It leaves the guest timer rates
and the test for an idle CPU unchanged. Across the three initialized
boots of about 96 host seconds each, the display process used 31.4,
31.1 and 17.7 host CPU seconds. Each boot reached seven application
watchdog requests by 48 C52 seconds. Once the AV processor stopped
entering that wait, it continued to run and consumed over 32,000
indirect register replies in each boot.

### Media scheduler wakeups

In two stock starts, the display CPU was still halted in the same
RAM wait on 142,720 of 252,979 scheduler checks and 110,221 of
198,644 checks. A comparison engine rechecked the seven instructions
and ready pointer directly before queuing work on that CPU.

A generated ARM program published a word after a varying delay of
9.4–9.71 guest ms. It measured the round trip to the waiting display
CPU with the 200 MHz board counter. Each run checked 256 replies and a
separate interrupt 18 wakeup. Both engines passed. With 4,096 replies
per engine, the median number of host time slices per run for the
display process and its supervisor fell from 25,263 to 15,612. The
99th percentile latency rose from 356 to 531 guest µs. Limited to
four host CPUs, it rose from 1,886 to 2,022 µs over 2,048 replies
per engine. The model keeps the CPU-side check. A reply in the same
timer tick can reflect a pause at the [controller deadline](#keeping-the-processors-together).

### Display CP0 Compare

The display CPU has two independent timers. CP0 Compare feeds input 0
of its external interrupt controller. The peripheral timer feeds input
18. Cause.TI reports Compare while Cause.RIPL reports the highest
unmasked priority. The [media model](../hardware/lumo-media.c) used to
notice a change in TI at the next poll or device access. A write to
Compare could clear TI and leave the old priority on the CPU.

A temporary generated guest repeated a single source test 32 times
per boot at 1×, 1× again, 1/2× and 1/4×. It read Count while waiting
for TI to rise and sampled Cause again just after writing Compare.
The earlier model still reported the old priority after 128 of 128
clears. The first sample with TI set lacked the selected priority
98 times. With the [Compare connection](../hardware/sx7-veic.patch),
all 128 samples on assertion and all 128 on clear had the expected
priority. These samples cannot rule out shorter transitions.

The [generated HDMI guest](../demo/sx7a_boot_media.S) also leaves the
display timer pending and reads Cause after five operations. No
external interrupt handler or peripheral read intervenes between
the Compare acknowledgment and the next Cause read.

| Operation | TI | Priority before | Priority now |
| --- | ---: | ---: | ---: |
| Stop timer 18 with its interrupt pending | 0 | 2 | 2 |
| Wait for Compare at priority 7 | 1 | 7 | 7 |
| Rearm Compare | 0 | 7 | 2 |
| Change the priority of timer 18 | 0 | 7 | 5 |
| Clear timer 18 | 0 | 0 | 0 |

All four earlier runs and six new runs matched the corresponding
column. These are interrupt delivery checks. They do not establish
the time taken by the stock scheduler to run a task.

**Reading one priority.** The model also drove the six RIPL bits as
individual inputs. A second generated test repeatedly requested
priority 63 and read Cause without reading Count, so the QEMU timer
could fire independently of the polling CPU. Of 1,024 first nonzero
readings, 507 fell between 1 and 62. Only priority 63 was programmed.
The [interrupt controller](../hardware/lumo-media.c) now changes the
six-bit priority in one operation. In four more trials at the same
speeds, all 1,024 first readings were 63 and all 1,024 acknowledgments
returned to zero. The HDMI check also holds both software interrupt
bits set for 16 transitions to verify that the priority update leaves
them intact.

### Media core clocks

The model used to run CP0 Count at one fixed rate and gave the AV core
both of its timers on one interrupt input. The stock firmware shows what
the M60-D1 needs.

| Core | Scheduler tick | Count | Core clock |
| --- | --- | ---: | ---: |
| Display | Compare on input 0. The firmware converts Compare to time with the clock select at `0x1500e938` | 288 MHz with the loader's setting | 576 MHz |
| AV | 3,500,000 counts per 10 ms, on input 1 | 350 MHz | 700 MHz |

The old Count ran at 160 MHz on both cores, so each sleep of the display
firmware took 1.8 times as long as it asked for.

The AV core also has a 4 ms driver timer on input 28. The model put it on
input 1, where the firmware took it for the 10 ms scheduler tick. The
scheduler ran 2.5 times too fast and the timer's own callback never ran.
That callback extends the 32-bit playback counter, which wraps every
21.5 s at 200 MHz. Without it the playback clock jumped back at each
wrap. Videos froze after about 21 s and a live channel froze at 99.1 s.
With separate inputs a 30 s video plays to its end, both in the preview
and on the full screen.

The [media checks](../tests/sx7a_media.c) cover the clock select, both
rates and the inputs. The generated HDMI guest compares the AV core's
Count with the 200 MHz board counter and checks input 1 before and after
it rearms Compare.

### Slower guest clocks and host waits

The ARM and both MIPS engines report time on the selected guest scale.
The host event loop needs the corresponding **host** wait. At quarter
speed a peripheral due in 200 µs of guest time is due in 800 µs on the
host. QEMU now converts each virtual delay before comparing it with
real-time events. Previously it repeatedly woke early and checked the
same timer. This conversion leaves guest timer periods, IRQ delivery
rules and the C52 watchdog unchanged.

After OK in the generated CPU demo, each of two quarter-speed runs
serviced 180 mixer frames over about three guest seconds. Two runs with
the previous wait calculation did the same. The three QEMU processes
together used 0.20–0.21 host CPU seconds with the correction and
1.12–1.13 s previously. Voluntary context switches fell from
591,934–594,373 to 54,611–54,844. At half speed they fell from
271,747–274,903 to 53,519–54,231. No skipped mixer or panel edges
were observed. These short, alternating trials measure host overhead
in the demo. They cannot predict a stock boot time.

At 1/6, 1/8 and 1/16 speed the demo serviced 108 mixer and 108 panel
boundaries with no skips in each 1.8 s guest interval. The C52 clock
and scaled host duration agreed within 0.2 ms across these samples.

### Controller clock

The model counts the C52's time in ticks, twelve for each count of its
timers. It runs at 144,000,000 ticks per second, which is 12
timer counts per microsecond. The stock program is written for a 24 MHz
crystal, and three of its numbers fit only this rate.

- Its basic tick is 1 ms.
- The divisor of its serial port, 13, gives 115,385 baud, 0.2% above
  115,200.
- The bit times in its table for HDMI-CEC are whole tenths of a millisecond.

A TV confirms it. The program repeats its CEC poll every 2,000 of its ticks
and announces the result with three pulses on ARM interrupt 80.

| Source | Rounds | Mean time per round |
| --- | ---: | ---: |
| TV | 44 | 2.0019 s |
| Emulator at 138.24 MHz | 27 | 2.0840 s |

At 144 MHz a stock guest repeats it every 2.00 s.

The earlier 138.24 MHz was an estimate from the 40-second watchdog limit.
The program does not count that limit from the request. It counts down at
whole seconds of a clock of its own and stops the board when the count
reaches one. A limit of N seconds therefore ends N − 2 to N − 1 seconds
after the request, which is 38 to 39 s for 40 and 23 to 24 s for 25. Two
resets on this page fit that. They came 40.262 s ([contention
run](#keeping-the-processors-together)) and 39.714 s ([instruction
counts](#arm-work-before-the-watchdog-deadline)) after the last request on
the earlier clock, which is 38.65 and 38.13 s at 144 MHz.

The ARM and both MIPS processors take their time from the same clock, so the
C52 seconds elsewhere on this page are guest seconds and stay valid. Only
the times that the controller's program measures by itself, such as the
watchdog limits and the poll, used to last 4.2% too long.

### C52 idle and wake

The [C52 core](../hardware/lumo-c52.h) advances its timers after each
instruction. In IDLE it executes none and advances them by one machine
cycle at a time, while the [board around it](../hardware/lumo-8052.h)
keeps serving the remote, the EDID memories and the CEC wire. An eligible
interrupt reaches its handler before the instruction after IDLE.

Accepting an interrupt takes one cycle, which the timers count as well.
The [two-timer check](BUILD.md#firmware-free-boot-check) shows it. At
Timer 0 overflow both timer low bytes are zero. The first two handler
instructions stop Timer 0 and then Timer 1, whose counts are then 1 and 2.
This keeps the model internally consistent. It does not establish the
interrupt latency of the physical part.

### ARM board timer

The [M60-D1 peripheral timer](../hardware/lumo-arm-timer.h) counts
5 ns ticks. The reload at `0xf502700c` and mode at `0xf5027014`
drive IRQ 57. Bit 1 in the status word at `0xf5027018` stays set
until acknowledged. Bit 1 of the mask at `0xf502701c` controls the
interrupt line. Clearing the mask now exposes an outstanding event
even if the guest stopped the timer. The four Cortex-A9 private
timers on IRQ 29 and the C52 watchdog run independently.

The timer now advances from its previous deadline. If several periods
elapse before the callback or a status access, one interrupt remains
pending and the next deadline keeps its phase. In a [model test](../tests/sx7a_arm_timer.c)
with each callback 200 µs late, the earlier schedule accumulated
200 ms of delay in 1,000 periods of 10 ms. The new schedule had zero
accumulated delay. At normal and quarter speed the generated guest
read pending status with the line masked. On unmask it acknowledged
IRQ 57 in the new build. The old build still returned 1023, the
interrupt controller's spurious ID.

Two half-speed boots of the prepared HDMI 1 card sampled reload
2,000,000 and mode 3 at 0.585 and 0.580 C52 seconds. Mode had returned
to zero at 0.795 and 0.773 s respectively. These samples of the
register mirror precede the timer change. The short interval does
not explain a controller reset tens of seconds later.

**Byte and halfword accesses.** A generated ARM program read zero
for the upper halfword of the 5 ns counter between two word reads of
4,225,354,851 and 4,225,350,433. In the same test a display MIPS byte
access failed to acknowledge input 18. The narrow accesses had seen
the backing register bytes instead of the live counters and interrupt
sources. The M60-D1 models now select the addressed bytes and strobe
only the lanes written. The [generated guest](BUILD.md#firmware-free-boot-check)
verified the counter range and a byte acknowledgment followed by a
clear input 18 in the full pending word. The [model test](../tests/sx7a_media.c)
also checks that writes to neighboring bytes leave both the display
and AV timers alone. These checks do not establish which widths stock
software uses.

**Repeated reads.** A temporary engine counted the full-width reads of
the 5 ns counter at `0xf5027004` on each ARM core during a normal-speed
boot of the prepared HDMI 1 card. It compared each read with the same
core's previous read. The run lasted 195 C52 seconds and covered the
interlaced visits above.

| ARM core | Reads | Equal to the previous read | Longest equal run | Backward |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 2,577,912 | 940,093 | 3,541 | 0 |
| 1 | 473,600 | 138,114 | 25 | 0 |
| 2 | 602,876 | 174,678 | 25 | 0 |
| 3 | 574,110 | 169,573 | 19 | 0 |

No read on any core went backward. Between 29 and 37 percent of reads
repeated the previous value. The counter follows QEMU's virtual clock,
which can stop advancing while the [controller pacing](#keeping-the-processors-together)
holds it. Assuming a device read on the SoC takes longer than one
5 ns tick, which was not measured, a repeated value is an emulator
artifact. It caused no observed failure. The guest stayed up with no
mixer or panel skip. The counting engine was temporary and is not in
the tree.

### Interrupts beside a TV

The board monitor's **ARM interrupts** topic counts each interrupt that the
guest accepts, by line. `/proc/interrupts` on a TV counts the same thing. On
December 22, 2026, both were read under similar conditions. The guest ran at
half speed on a busy host, with engines from before the change of the
[controller clock](#controller-clock) and of the [display
clocks](#display-processor-and-panel-clocks). Its Home was still loading.
Numbers are interrupts per second of the TV or the guest.

| Interrupt | TV, Home | Guest, Home | TV, HDMI 5 | Guest, HDMI 5 | What explains the difference |
| --- | ---: | ---: | ---: | ---: | --- |
| 29, core timers | 915 | 3,042 | 723–756 | 1,674 | The viewing-data service, which does not run on the TV |
| 36 and others, each GPU pixel core | 7.9 | 1.6 | – | – | What Home drew at the time |
| 46, display processor | 0.30 | 2.88 | 0.03 | 0 | What Home drew at the time |
| 50, USB | 8.2 | 0 | 8.2 | 0 | A USB stick in the TV |
| 61, Ethernet | 91 | 21 | 10.6 | 0.9 | Network traffic |
| 62, eMMC | 12.0 | 5.7 | 0.3 | 1.9 | Not examined |
| 80, controller events | 2.48 | 1.64 | 2.46 | 1.64 | Two more groups every 8 s on the TV, see below |
| 81, controller replies | 0.96 | 0.68 | 0.95 | 0.68 | The same groups |
| 83, I²C | 44.8 | 24.1 | 10.5–12.0 | 15.0 | **Auto Brightness** was on in the guest and off on the TV. It reads the light sensor once a second, with 8 interrupts |
| 116, picture mixer | 119.5 | 107.8 | 119.6–119.7 | 116.1 | The driver clears two flags on one visit [when they nearly coincide](#mixer-interrupt-rates), more often on a busy host |

On both, the controller reports its CEC poll every 2 s with three events and
one reply, and answers a watchdog request every 5 s with one of each. The TV
adds two groups of three events and one reply every 8 s. Their cause is not
known. A CEC device alone does not explain them: with the virtual player or
sound bar the guest stayed at its rates.

With the current clocks the guest's picture mixer reached 119.4 interrupts
per second on Home and 119.7 on HDMI 5. On HDMI 1 at 2160p60 it reached 116.1
and the TV 118.5.

The threads of both kernels tell the same story. On HDMI 5 they woke 859
times per second on the TV and 3,639 times in the guest. The viewing-data
service alone made 2,794 of those. Most of the stock software's periodic
threads were within a few percent of each other. The display timer's thread
sleeps for 5 ms and woke 197 times per second on the TV and 158 times in the
guest, where each wake-up came later on the busy host.

Two differences came from the emulator and are corrected: the converter had
no [event wire](HARDWARE.md#hdmi-5-cable-events), and the [second SD
host](HARDWARE.md#second-sd-host) stayed silent.

### Speed beside a TV

On December 23, 2026 the stock software started twice at normal speed on the
development host, a 16-core computer that was doing other work as well. The
table compares when some of its processes started with a TV of December 16.
Both columns are seconds on the kernel's clock. That clock starts about one
second later in the emulator.

| Process | TV | Emulator |
| --- | ---: | ---: |
| `plfApp` | 5.0 | 4.0, 3.8 |
| `amapp` | 7.8 | 6.7, 6.7 |
| `manage` | 8.5 | 7.1, 7.1 |
| `sysapp` | 8.7 | 7.5, 7.7 |
| First process of the web shell | 10.4 | 9.0, 9.2 |

The process that draws Home started after about 23 s on both. One other
process of the web shell took 26 and 33 s in the emulator and 12.7 s on the
TV. The reason is not known.

After 51 s the four processors had worked 111 s on the TV and 182 s in the
emulator, 32 s of that in `storaged`, which was paused on the TV.

At rest on Home the emulator needs about four of the host's processors: 2.6
for the ARM cores, 1.0 for the AV core, whose program polls all the time, and
0.6 for the display core, the window and the controller.

## Startup comparisons

### Matched starts with an empty factory filesystem

These offscreen tests began with fresh copies of the same group 215
installation, M60-D1 converter 39, the published empty factory
filesystem, original services, HDMI 1 and 5 RGB charts and no sensor.
The host gave the processes low scheduling priority. Each start had
four ARM cores with the usual multithreaded scheduler. **Worker** used
QEMU's existing read path. **Cache** allowed the nonblocking sector
read described under [Storage](HARDWARE.md#reading-the-bench). Both used the
earlier byte-at-a-time SD bus.

The first flip and IRQ 116 re-enable are ARM seconds. Both request
columns and the outcome use C52 seconds. A dash means no observed
25-second delivery before the stop.

| Guest speed | Reads | First flip | Unmask | First 40 s | First 25 s | Outcome |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| 1× | Worker | 29.800 | 29.900 | 31.690 | — | Reset at 72.231, release at 74.830 |
| 1× | Cache | 28.950 | 29.038 | 29.953 | — | Reset at 69.901, release at 72.499 |
| 1/2× | Cache | 15.200 | 15.285 | 16.348 | 42.985 | 9 application requests by 86.829 |
| 1/2× | Worker | 15.117 | 15.214 | 18.351 | 42.627 | 9 application requests by 86.818 |
| 1/4× | Worker | 13.717 | 13.800 | 15.694 | 39.815 | 8 application requests before shutdown |

In each first boot the CPU had already acknowledged IRQ 116 after
unmask when the controller received the 40-second request. Neither
receiver showed lock at the masked pulses. In the first four runs
the sampled active geometry changed from 3840 × 2160 (4640 × 2200
total) to 1920 × 1080 (2200 × 1125 total) after unmask. The two
normal-speed resets followed the request by 40.541 and 39.948 s.
The controller kept running through both releases. These observations
do not establish why the controller reset the main processors.

Both half-speed runs completed 391,471 reads with no reported card
errors. The cache path reduced cumulative host read time from 3.256 s
to 0.632 s. Time to the first application request was similar. Faster
reads alone did not prevent a reset at normal speed. Host contention,
clock scale and guest scheduling can affect the result.

Two further starts kept the cache path and all four cores but ran
the ARM cores on one host thread. The controller asserted reset at
69.895 C52 seconds at normal speed and 41.772 s at half speed, before
either watchdog request in each case. The normal desktop continues
to schedule the ARM cores on separate threads.

In the quarter-speed run, a virtual Power press at 65.001 C52 seconds
during the color cycle blanked the panel. The first observed stop
signal was reset at 79.420 s. After six simulated seconds in standby,
a cold boot replaced the controller and kept the same working card.
The new controller received the 40-second request at 6.187 s and the
first 25-second request at 18.790 s. At 100.197 s it had seen 17
application requests. The cover was clear, both full-size graphics
pages were transparent and the language screen had not appeared.
This is a separate failure to produce setup graphics after startup.

Another quarter-speed trial used the cache path and no cables. During
the first 5.218 s mixer mask the four ARM cores acknowledged 528, 664,
681 and 517 private timer interrupts. The C52 received the 40-second
request at 7.460 s, just before the first flip at 7.569 s on the same
clock. The first 25-second request arrived at 20.349 s. Pressing the
virtual panel Power button at 65.005 s turned the whole picture black
while the video fill was still green. The C52 asserted reset at 78.716 s.
A cold boot from standby put the controller back at zero and produced
the first 25-second request at 15.921 s. At 130.033 s it had received
23 such requests. Neither the mixer nor the panel had skipped a frame.
The graphics pages remained transparent, with no GPU draws or language
screen observed.

### HDMI lock during warm restarts

With the same factory card at normal speed and charts on HDMI 1, 2
and 5, the C52 asserted reset at 74.052 s and 132.929 s. It released
reset at 76.653 s and 135.525 s. Both resets followed a 40-second
request without a 25-second delivery. No keys were pressed. The C52
kept its clock, the working card accumulated writes and the main
processors started over. The main receiver selected HDMI 2 early on
each start. On both restarts the hot-plug and display data lines for
HDMI 2 were high before the first observed lock.

| ARM start | First HDMI 2 lock | Locked / masked IRQ 116 pulses | Matching reads at pulses | Primary flip | Unmask | Unmask to CPU ack |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Initial | — | 0 / 1,403 | 0 | 28.700 s | 32.881 s | 2.595 µs |
| First release | 2.444 s | 823 / 823 | 0 | 21.317 s | 21.402 s | 384.344 µs |
| Second release | 2.441 s | 830 / 830 | 0 | 21.650 s | 21.749 s | 315.644 µs |

Times in the table use the ARM clock of each start. The primary flipped
during the mask on all three. A CPU acknowledged the pending interrupt
before the next rise each time. The second restart reached the first
25-second request at 183.268 C52 seconds, 32.083 s after its 40-second
request. The trial ended at 184.715 s. No matching HDMI 2 timing read
or route was observed. The two warm starts had similar display timing
but different startup outcomes.

Repeating this test with the [400 MHz timestamps](#video-timestamps)
gave a reset at 69.895 C52 seconds and release at 72.493 s. The first
start had 147 skips during the first mixer mask. The restart had two.
HDMI 2 was locked on all 1,107 masked pulses of the restart, again
without a matching read. The C52 received the 40-second request at
87.440 s and the first 25-second request at 124.623 s, a gap of 37.183 s.
It received 13 application requests by 194.286 s. The card retained
the writes of the first start, so the repeat cannot isolate a clock
effect.

### Setup after a normal shutdown

Three offline trials used the empty factory filesystem, original services
and no cables. Each used a fresh working copy. The virtual panel Power
button was pressed at 65 C52 seconds. After six seconds in standby,
each cold boot kept the working card and started the C52 back at zero.
The application events below are the first observations in periodic
samples of stock diagnostics. A setup announcement alone does not
establish a wizard request or a rendered page.

| Speed and video counter | Start | Setup announced | First 25 s request | Launcher withheld startup |
| --- | --- | ---: | ---: | ---: |
| 1/2×, 100 MHz | Fresh | 33.032 s | 37.678 s | 53.121 s |
| 1/2×, 100 MHz | Cold | 21.950 s | 26.493 s | — |
| 1/4×, 100 MHz | Fresh | 16.922 s | 21.937 s | 39.979 s |
| 1/4×, 100 MHz | Cold | 12.919 s | 17.093 s | 36.973 s |
| 1/4×, 400 MHz | Fresh | 17.942 s | 22.426 s | 39.988 s |
| 1/4×, 400 MHz | Cold | 10.907 s | 15.965 s | 30.942 s |

All times use the C52 clock of that start. A dash means the event was
not observed. The guest initially reported Welcome and burn-in enabled.
During shutdown it reported burn-in disabled with Welcome still enabled.
Those settings persisted through all three cold boots. The last pair
used the corrected [video timestamps](#video-timestamps).

The half-speed cold boot reached 20 application watchdog requests
by 125.394 s. The quarter-speed cold boots reached 23 by 132.477 s
and 129.457 s respectively. None produced a language page or a GPU
draw. Both full graphics pages were transparent. At quarter speed
the mixer and panel serviced 7,907 and 7,906 boundaries on the earlier
build and 7,721 each with the corrected timestamps. Neither counter
recorded a skip. This separates the missing setup graphics from an
early restart. It does not explain the launcher's decision.

### Full-sector eMMC transfers

The SD controller normally supplies a complete 512-byte FIFO buffer.
During CMD18 and CMD25 the card previously consumed one byte per
callback. The [M60-D1 engine](../hardware/sx7a-sector.patch) now copies
a full sector in one callback for ordinary user reads and writes and
boot partition reads. A partial buffer, an unfinished sector or a
different block length keeps the byte path. The card still checks
addresses, advances its state and performs each backend transfer one
sector at a time. The [generated test](BUILD.md#firmware-free-boot-check)
covers both paths.

An offscreen trial interleaved the two ARM engines on the same host.
The test loader read 1,920 KiB from boot0 and wrote the same bytes to
the disposable user area. Each transfer crossed 479 SDMA boundaries.
The host compared every byte and the sectors bordering the write.
Both engines used the same cache path and ran the same controller and
media programs. The table gives medians from eight normal-speed boots
per build. The ARM counter at `0xf5027004` counts down in 5 ns steps and
timed the complete commands. The host totals include the small demo
counter transfers.

| SD bus | CMD18 | CMD25 | Host read total | Host write total |
| --- | ---: | ---: | ---: | ---: |
| Byte | 196.752 ms | 229.569 ms | 3.002 ms | 30.650 ms |
| Sector | 4.966 ms | 20.533 ms | 2.299 ms | 18.114 ms |

Four stock starts at normal speed used fresh copies of the same
factory installation with the original services, corrected video
timestamps and RGB charts on HDMI 1, 2 and 5. Only the ARM engine
changed. The first row is the [earlier repeat](#hdmi-lock-during-warm-restarts).
Flip and unmask times use ARM seconds. The skip count covers the first
IRQ 116 mask. Watchdog requests and resets use C52 seconds.

| Bus | First flip | First unmask | Mixer skips | First 40 s | First boot outcome |
| --- | ---: | ---: | ---: | ---: | --- |
| Byte | 29.188 | 29.257 | 147 | 29.971 | Reset at 69.895 |
| Sector | 14.817 | 14.913 | 0 | 15.848 | Reset at 57.086 |
| Sector | 14.233 | 14.331 | 0 | 15.799 | First 25 s at 44.989 |
| Byte | 26.550 | 26.540 | 88 | 29.941 | First 25 s at 64.286 |

The two resets preceded any 25-second request. On each working card
the next warm start reached one, at 124.623 and 98.157 C52 seconds
respectively. Whole sectors reduced early delays on this host. Each
build still had one first-boot reset in two trials. In the last run
the primary flipped 10.106 ms **after** unmask.

At half speed with HDMI 1 and 5, a fresh full-sector run reached
the first 25-second request at 23.806 s and 13 by 90.862 s. The mixer
and panel each serviced 5,426 boundaries with no skips. These tests
kept the same controller clock and watchdog intervals throughout.

### ARM event wakeups

A Cortex-A9 `SEV` sets one pending event on each core. Repeating it
before `WFE` consumes the event still leaves one pending bit. The
[engine](../hardware/sx7-locks.patch) atomically sets that
bit and asks QEMU to wake a remote core on the first transition only.
After consumption the next event can wake the same core again. The
guest still has four ARM CPUs, the same timer rates and the original
watchdog intervals. Interrupts between cores follow a
[rule of their own](HARDWARE.md#locks-and-wake-ups-between-processors).

In two separate profiler runs, a 1.3 s sample beginning at 18 C52
seconds recorded 467,688 and 894,463 calls to the event helper. Across
the ARM process, waits on the main QEMU lock's condition variables
fell from 497,578 to 17,054. The guest can reach different work in
the same interval. These totals include waits for other reasons.

Four separate normal-speed starts used the same fresh factory card,
original services, M60-D1 converter and RGB inputs on HDMI 1, 2 and 5.
Each used a separate working copy, full-sector transfers and the
provisional shared 60 Hz display clock. Only the ARM engine changed.
Times are C52 seconds from controller start.

| Remote wakeups | First 40 s request | First 25 s request | Gap | First boot |
| --- | ---: | ---: | ---: | --- |
| Every event | 15.570 | — | — | Reset at 57.204 |
| Every event | 15.962 | 54.485 | 38.523 | 5 application requests |
| First pending event | 12.004 | 31.034 | 19.030 | 10 application requests |
| First pending event | 13.074 | 36.843 | 23.769 | 8 application requests |

Each trial lasted about 77 host seconds. Both runs with fewer wakeups
reached the application sooner and kept the stock color cycle. Neither
showed the language page. These results on one host cannot guarantee a
successful boot under a different load.

Another experiment checked all four pending bits before taking QEMU's
global lock. Six generated trials completed 65,536 handshakes per core.
Eight fresh stock boots followed in alternating pairs at normal speed
with [controller pacing](#keeping-the-processors-together). The table
shows the first application request in C52 seconds. Each column lists
two boots. The four-CPU order was current, experiment, experiment,
current. The 32-CPU order was reversed.

| Host CPUs | Current | Extra check |
| --- | --- | --- |
| 4 | 54.770, reset | 56.526, 54.325 |
| 32 | 58.919, 61.230 | 62.075, 44.434 |

The observed ranges overlap. Board delay varied between 12.153 and
65.240 s across the runs. With this variation, the trials do not
establish a repeatable benefit. The current engine has such a check. It
takes the lock only to wake a core that sleeps, which pays off together with
the [other changes](HARDWARE.md#arm-engine).
