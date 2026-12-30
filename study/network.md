# Desktop network design

**First use.** Opening Browser or using SSH asks “Let the desktop use
the Internet?” Offer **Allow** and **Not Now**, with the decision
changeable in Desktop Settings. Until Allow, make no connection or DNS
query. Give Browser and Desktop separate **Allow home addresses**
switches, both off. A blocked SSH request points to that setting.
Internet stays out of Start until the controls below pass.

Keep the desktop and each tab in separate namespaces without external
routes. A supervised, unprivileged relay outside receives one private
channel per client, bound to its permissions by the supervisor. It owns
the outward sockets and forwards bytes. No connected socket passes to
the client. Every grant has one unnamed Unix control socket pair.
Only the guard holds the writer, marked close-on-exec. The relay gets
the other end across exec and reads its class and home bit once. The
listener, queue, resolver wait, numeric connects and data transfers all
poll it without consuming EOF. Closing the writer or losing the guard
wakes them and ends that relay process. A home permission change revokes
only that client's grants. Internet off or a new route snapshot revokes
both clients. Never reuse answers after a change.

Only the tab's network worker reaches its private loopback SOCKS5
adapter. Use [WPE 2.54.6](https://deb.debian.org/debian/pool/main/w/wpewebkit/wpewebkit_2.54.6.orig.tar.xz)
`webkit_network_session_set_proxy_settings` with no exclusions. Disable
WebRTC, speculative DNS and direct connections. WebKit checks TLS against
a read-only CA bundle. If the clock is unset, show “Set the TV clock
before browsing.” Never offer a certificate override. Replacing a renderer
leaves the same network session,
tab budget and policy in place. Neither renderer, the window nor Qt
inherits a channel. A page gets no direct DNS, sockets, desktop files
or Lumo services. SSH uses a separate desktop connector. Keep UDP off
until a bounded mosh path is tested.

The [name service](names.md) uses only the resolver pinned by the guard.
Check literals and every answer before connecting to a pinned numeric
address. Reject mixed answers. Repeat on each new connection, including
redirects. Always deny the TV's addresses, loopback, link-local, multicast,
broadcast and ambiguous or translated forms. Admit private and directly
connected unicast only with home permission. Reject other special ranges
using the IANA [IPv4](https://www.iana.org/assignments/iana-ipv4-special-registry/)
and [IPv6](https://www.iana.org/assignments/iana-ipv6-special-registry/)
registries. Stop on stale interface or route information.

**Second barrier.** The ARM guest running the TV's 3.10 kernel lists
`owner` and `filter` in both IPv4 and IPv6 matches and tables. Use separate
relay UIDs for Internet only and home access. Deny TV addresses to both
and home addresses to the first. Keep resolution with the trusted resolver.
Require both firewalls before enabling access. Registration alone does
not prove enforcement.

**Limits per tab.** In the pinned WPE source,
`Source/WebCore/platform/network/soup/SoupNetworkSession.cpp` lines
103–119 set 256 connections per session, six per host and 115 seconds
for the library's own idle pool. The public API has no matching
connection limit. Keep a separate FIFO for each tab and for SSH.

* Admit 32 TCP streams per tab including six opening. Keep SSH separate
  with 12 streams including four opening. Queue up to 48 more per client
  in accept order. Give the SOCKS greeting and request three seconds.
  Send a SOCKS failure for a full queue. Drop a waiter on client close.
* When all 32 slots are taken and another connection could start, the
  first waiter can retire the longest idle stream after ten quiet seconds.
  Check both pumps under the same lock. Skip a half-close, pending copy,
  readable input or outstanding socket write on any of the four endpoints.
  Wait for both pumps to finish before reusing the slot. No timer runs
  for eviction when the queue is empty. SSH has no idle eviction.
* Allow two concurrent DNS queries and up to six waiting per browser tab.
  Both admission and waiting for DNS
  share a 15 s deadline from acceptance. Each lookup has three seconds
  once admitted. Validate every answer before excluding families without
  a default route. Preserve order, remove duplicates and divide one 10 s
  connect budget among up to three candidates without resolving again.
* Allocate 16 KiB for a read and release it when its last byte has been
  sent. Pause reads while any bytes are pending. Browser transfers
  have a five-minute idle limit. SSH waits indefinitely with TCP keepalive
  after 60 s, four probes 15 s apart. After either side sends FIN, stop
  after 60 s without forwarding a byte. Each successful write in either
  direction renews the deadline across both copies of a browser stream.
  The third poll entry is the control socket. There is no periodic check.

**Proof in an isolated guest.** With synthetic DNS and endpoints,
require zero queries when off, a public success when on, and a home
success only for the granted client. Count zero arrivals for a TV
alias, mixed answers, rebinding, a redirect home and a direct connection.
Repeat across a site change and revoke mid-transfer. For each denial,
deliberately feed the checker a forbidden arrival and require failure.
Test both firewall identities independently. Require an unset clock and
a bad certificate to block HTTPS. Count zero speculative queries and
WebRTC traffic. Saturate one tab and time SSH and a second tab alongside it.

## Bare transfer cost in the ARM guest

The [relay_bench example](../bridge/examples/relay_bench.rs) needs the
private ARMv7 guest with the TV kernel. It creates a new network namespace,
requires no IPv4 route and uses only its own loopback. Stage the example
like `browse` in the outer guest. It takes no arguments.

| Offered Mbit/s | Direct Mbit/s | Through both copies Mbit/s | Adapter CPU ms | Relay CPU ms | Sum as % of a guest core |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 5 | 5.000 | 5.000 | 40.5 | 25.4 | 1.65 |
| 15 | 15.000 | 15.000 | 36.1 | 34.3 | 1.76 |
| 30 | 30.000 | 30.000 | 56.5 | 57.7 | 2.85 |

The sender paced 20 ms blocks for one second of warmup and four seconds
of measurement. The receiver verified every byte and the final EOF.
Two threads copied TCP to a Unix socket pair and back to TCP in chunks
of up to 16 KiB. Thread CPU clocks exclude the sender and receiver.
This measures one-way copy cost. It omits connection handling, DNS,
policy, TLS and real network I/O. The 15 Mbit/s result passes the guest
gate. Repeat on the TV before drawing conclusions about its 800 MHz
Cortex-A9.

## Waiting and revocation in the ARM guest

Use one disposable guest from this study. Stage the signed packet filter
tools in `/data/relay-tools`. Each test builds a separate network with
only private loopback aliases. Its simulated route snapshot describes
which families the relay may try. There is no external route, host DNS
lookup or public page.

* Run the ARM examples `relay_guest` and `relay_lifetime` without
  arguments. Both owner filters rejected the TV aliases, and only the
  home identity reached the home aliases. With 32 active streams, a
  waiter cancelled on close and another advanced on release. A second
  tab exchanged bytes in 2.80–3.15 ms. The desktop connector took
  2.79–3.87 ms. After changing the SSH home permission all 33 browser
  streams still exchanged bytes.
  A silently dropped first destination cost 5.01 s on each identity.
  The second answered from the same lookup.
* The separate guard sent one grant across exec to UID 26200. The
  listener exited normally in 2.08 ms on revoke and in 1.06 ms on
  guard SIGKILL. A subreaper verified the exact worker and exit status.
  This check deliberately omits the additional parent-death signal used
  in the page fixture.
* `bash "$S/idle-build.sh"` compiles the pump at `d8b1c33` and the
  current one. Stage and run `relay-idle-old` then `relay-idle-new`.
  Sixty quiet browser paths use 120 pumps. Each path passed a round trip
  before and after ten idle seconds. Process CPU fell from 459.17 ms to
  0.296 ms, or 4.591% to 0.003% of one guest core. These are guest CPU
  clocks. They do not predict absolute cost on the TV.
* The focused Rust tests check deadline arithmetic at the five-minute
  and one-minute boundaries. Shortened real timers exercise expiry and
  blocked writes. They also check all four TCP keepalive options, strict
  queue order, overflow reply bytes, waiting for a DNS slot and dropping
  unroutable families after validating the whole answer set.

For a browser replay, run `bash "$S/build-links.sh" --many-old` then
`bash "$S/ask.sh" '/data/browse /data/browser-root /data/desktop --https'`
with empty stdin. Read `/data/desktop/home/Home/browser-check` in the
guest even when the run fails. Repeat with `--many`. Both builds use
the same local certificate, four PNGs on each of ten names and the
same resolver. Eight names answer after 140 ms and two never answer.
The page publishes a colour containing both counts after all 40 load
or error events. Qt reads it from the delivered frame. The old control
uses the original relay at `d8b1c33` and adapter at `b105613`, changing
only fixture name resolution. The two old runs failed with 3 and 4
of the 32 reachable images. Both replays of the queued relay reported
`MANY loaded=32 unexpected=0`. The final replay went from document
commit to load completion in 14.35 guest seconds, including the eight
timeouts. This measures a page designed to saturate DNS.

## Persistent HTTP connections and relay memory

Repeat the browser replay with `--keep-old` and `--keep`. The test
server keeps HTTP/1.1 connections open after every TLS response. All
20 image hosts answer. With the 12-slot relay at `574cf4d`, the first
page rendered 21 of 40 images across ten names and reported 19 errors.
The updated relay delivered all 40, then all ten on a link to a page
using ten fresh names. Qt verified the result from the pixels on both
pages. The guest took 9.92 s and 0.47 s from each document commit
until load completion. A saturated queue can still impose a wait.

Run `bash "$S/memory-build.sh"` in the prepared study scratch and stage
both `relay-memory-*` binaries alongside `relay-tools`. A separate guest
process drives both ends. The relay sums RSS in its own `/proc/self/smaps`.
The numbers include the relay and its threads. They exclude the driver,
the browser and kernel socket memory. Busy readings are samples during
bidirectional 16 KiB transfers. Actual peak use can be higher.

| 32 streams, relay RSS in KiB | Before streams | Quiet | Moving | Moving with one waiting | Quiet again |
| --- | ---: | ---: | ---: | ---: | ---: |
| Buffers kept for stream lifetime | 244 | 1,448 | 2,996 | 3,000 | 3,008 |
| Buffers on demand | 244 | 620 | 692 | 644 | 652 |

Both runs verified five complete rounds with no moving stream evicted.
The 33rd client waited and cancelled. If every direction on both hops
backs up at once, the payload buffers alone can still reach 2 MiB.

## Draining a slow reader

Run `bash "$S/drain-build.sh"` and stage `relay-drain-fixed` and
`relay-drain-current` in the ARM guest. The fixed control changes only
the timeout calculation. The TCP sender supplies 4 MiB then closes its
write side. A duplicate of the receive socket must see `POLLRDHUP` with
64 KiB still to deliver. The reader spreads those final bytes over the
rest of 90 seconds, in steps of 512. Both paths use the real 60 s timeout.

The fixed control saw FIN at 135 ms. It delivered 4,173,632 bytes in
61.917 s, losing the last 20,672 bytes. Its Adler-32 was `3d05a4b8`.
The updated relay saw FIN at 137 ms and delivered all 4,194,304 bytes
in 90.000 s. Both checksums were `a35fde30`. The reader also checked
every byte, both pump results and the final EOF.

## HTTPS controls

The same procedure with `--deny` simulates an unset clock for one
navigation. That request produced `TIME` before any network worker
started for it. Reload used the guest clock and an unrelated private
CA. The view exited with 30 and the window reported `CERT` before
the site committed. There is no certificate override. The study's
clock check rejects dates before 2026. A TV integration must also
check the TV's synchronization state.

The earlier intermittent WPE network worker loss occurred once in
the initial local page of the first image replay and once before
the certificate check. Both recovered on the single allowed restart
before painting. The traces recorded NET relay EOF and code 82.
A later [offline startup investigation](net-starts.md) reproduced
the same watchdog interval and found a GIO type registration deadlock.
There were no stacks for these two earlier events. No public site, live
resolver or physical network was involved. Internet stays out of Start.

## Five fixed HTTPS visits, 2026-12-30

Each row uses a new ARM guest and profile, one HTTPS navigation and the
128 MiB tab cap at `d05a08e`. The private harness used a pinned CA bundle,
a set clock, public addresses only, the blocker on and autoplay off.
The lab run leaves Start unchanged. The letters follow the approved order.

| Visit | Launch to navigation ms | First frame ms | Load end ms | Tab peak MiB | Minimum free MiB | Names | TCP | Blocked | DNS retries | Wheel events | First change ms | First shift ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 1863 | 1095 | 963 | 48.9 | 828.8 | 1 | 1 | 0 | 0 | 5 | 74 | 74 |
| B | 1842 | 3241 | 3540 | 69.5 | 815.2 | 1 | 1 | 0 | 0 | 5 | 1110 | 1728 |
| C | 2003 | 6801 | — | 122.1 | 769.9 | 5 | 6 | 0 | 0 | 0 | — | — |
| D | 1991 | 11774 | 759 | 78.9 | 809.3 | 1 | 2 | 4 | 0 | 5 | 251 | 451 |
| E | 2020 | 35174 | 40458 | 99.2 | 782.0 | 5 | 5 | 4 | 0 | 5 | — | — |

Times use the guest monotonic clock. First Qt frame and WebKit load end
both start at navigation. Load end can precede display. Peaks include
file pages. Free is sampled guest `MemFree`. Counts cover distinct
resolved names, successful TCP connections, refused relay requests and
UDP resends. The relay cannot count individual URLs inside TLS.
Change measures the first altered rows after input. Shift requires
matching moved rows. C stopped for memory before scrolling. E delivered
no new frame during the wheel sequence and two seconds of observation.

### Pressure settings on the 1:1 surface

The pinned WebKit context copies the settings at construction. The network
session setter also copies its configuration before the first session.
Each worker measures resident memory independently. At a 128 MiB tab cap
the view supplies 112 MiB, 42 MiB conservative and 56 MiB strict, a
one-second interval and a zero explicit kill threshold. The outer group
and the 96 MiB RSS stop still cover the combined processes. The guest
checked all five settings and the identity of the web view's context.
The run does not establish how much memory WebKit released.

Visit C repeated once with this configuration. First picture took
6493 ms, then the guard stopped the tab before scrolling. The memory
message and Reload were visible. Minimum guest free memory was 764.5 MiB.
The highest sample equalled the kernel high water mark of 118.58 MiB.
At that sample the memory controller counted 96.34 MiB RSS and 22.16 MiB
cache, including 11.89 MiB on active and inactive file lists. The balance
of cache includes shared memory. The counters are read separately.

The last collection reported a 5675 KiB heap, 7978 ms before the peak.
It overlaps the process charges. This build exposes no peak breakdown by
script, decoded images and internal rendering buffers. Each 1260×533
ARGB output surface is 2.56 MiB. Neither that calculation nor the network
sizes measure the decoded image cache. The repeat also changed the page
geometry, so the 3.5 MiB difference cannot be assigned to cache relief.

### Separating page time from copying

The disposable HTTPS replays served saved responses on loopback with a
local certificate and no uplink. Neither page data nor the test profile
is part of this checkout. All times below are guest measurements.
The outer observer sampled each thread's CPU counters at 100 Hz tick
resolution every 50 to 100 ms. A tick near a boundary may be assigned
to the neighboring interval. CPU times across threads can overlap.

On B the server delivered all 24 responses. The logo's intrinsic and
displayed sizes were both 50×61. The banner clipped a 130 px heading
inside a 120 px box. Six stylesheets arrived. The document reported all
16 inline images complete before either burst. A moving image changed
between bursts. Both started at scroll offset zero.

| B, five ticks at 6 Hz | First burst | Second burst |
| --- | ---: | ---: |
| Input after WebKit load end, ms | 5007 | 20025 |
| First page wheel listener, ms after input | 201 | 42 |
| First document scroll notification, ms | 522 | 60 |
| First shifted WPE buffer, ms | 1126 | 799 |
| First shifted Qt paint completed, ms | 1161 | 833 |
| Page main thread CPU to movement, ms | 1120 | 790 |
| Pixels in first reported damage | 671580 | 671580 |
| Pixels with changed values | 246117 | 184194 |
| Pixels transferred | 671580 | 671580 |
| Visible scroll changes | 4 | 4 |

The 1260×533 surface went through the noncomposited CPU path.
In WPE 2.54.6 `NonCompositedFrameRenderer::updateRendering` updates
layout and calls `drawRect` on the same thread. There is no separate
tile worker to time here. The first moving frame covered the entire
surface in both bursts. WebKit reported no active load at input.
No image decoder thread accrued a tick before first movement.
Synchronous image work on the main thread remains possible.

From scroll notification to buffer arrival took 604 and 739 ms.
These intervals include rendering and dispatch. From buffer arrival to
Qt paint completion took 36 and 35 ms. That includes the diagnostic
pixel comparison (4.8 and 4.5 ms), the read-only transfer (3.3 ms
of `pread` in each), queueing and the final Qt draw (9.6 and 10.6 ms).
The timings end at Qt drawing. No display scanout was measured.

### Why the first layout on D took seconds

The two shipped faces were both DejaVu Sans. Without an alias, Skia's `FontFamilyNameMatches` rejected that result for `serif`.
`FontCache::fontForFamily` caches the miss, but `lastResortFallbackFont` still asks `matchFamilyStyle(nullptr, …)` on each fallback.
With no family in that pattern, `FcPatternGetString` returned `FcResultNoMatch` 65,536 times in the ARM probe (27.824 ms).
Skia's `AnyStringMatching` stops on `FcResultNoId` or 65,536. A named family gave one match and one `NoId` in 37 µs.
Use [the aliases](fonts.conf) first. Caching the last-resort result per description until font invalidation is a possible engine follow-up.

Two separate closed replays used the same 43 stored objects. All 44
requests through the first frame succeeded. Some later requests were
absent from the archive, including 24 misses in the scripted control.
Disabling page scripts gave 11,714 ms to first WPE frame versus 11,708
with scripts enabled. The earlier user-visible load-end signal preceded
both DOM completion and the first paint.

On the uninstrumented replay, from load end to first buffer the WEB
main thread used about 10.63 CPU seconds in 10.90 elapsed. NET main
used 200 ms, NET receive 30 ms, UI main 80 ms, UI pressure 20 ms and
WEB receive threads 30 ms. CPU ticks are 10 ms. The first animation
callback preceded the buffer by 143 ms. Delivery and Qt took 38 ms.

An offline guest parent sampled the WEB leader every 50 ms in a
separate replay. There were 234 program counters from load end to
first buffer, with 104 ms total sampling overhead. The instrumented
first buffer arrived at 12.54 s. WPE, Fontconfig and libc debug files
matched the ARM build IDs. Counts attribute call stubs to their targets.
The FreeType entry groups two unresolved PCs by library. Possible
return addresses corroborate the path and carry no extra sample weight.

| Sample location | Count | Share |
| --- | ---: | ---: |
| FcPatternObjectPosition | 48 | 20.5% |
| strcmp | 40 | 17.1% |
| FcObjectLookupIdByName | 36 | 15.4% |
| strlen | 30 | 12.8% |
| FcPatternGetString | 22 | 9.4% |
| FcPatternObjectGetWithBinding | 14 | 6.0% |
| FcObjectFromName | 10 | 4.3% |
| SkFontMgr_fontconfig::AnyStringMatching | 3 | 1.3% |
| WTF::fastMalloc | 2 | 0.9% |
| FreeType | 2 | 0.9% |

Both string functions returned into Fontconfig. One PC fell in HarfBuzz.
There was no separate large group in WOFF2, selector matching or script
execution. Inotify saw six local TTF opens over 11 ms near the start
of the gap and one more 774 ms later.

Built-in WEB Sysprof marks counted four style passes from navigation
through first display. Three short passes occurred around commit and
loading. The first rendering update after load end included one style
pass and one layout. Neither run lost a mark. No pressure handler ran
in the gap. The first later release in the control cost 438 ms.
The trace identifies the rendering update but cannot identify every
DOM invalidation or separate drawing from final dispatch.

| D, same capture and instrumentation, ms | Original | Only serif alias |
| --- | ---: | ---: |
| Navigation to load end | 817 | 726 |
| Last style pass, including tree construction | 3822 | 489 |
| Tree construction within that pass | 3098 | 187 |
| Layout | 6985 | 260 |
| Rendering update end to first WPE buffer | 144 | 111 |
| Navigation to first WPE buffer | 11802 | 1627 |

### Browser fonts and cache

Install the existing regular and bold faces plus `DejaVuSansMono.ttf`
from Debian `fonts-dejavu-mono` 2.37-9 (343,140 bytes, 204,600 with
`gzip -n`). The last weak choice keeps later named CSS families eligible.
The generic math and emoji names have the coverage of DejaVu Sans only.
The ARM check matched all twelve aliases plus an unknown and an empty
family. Only the two monospace aliases selected Mono.

Generate the cache with the runtime's ARM Fontconfig 2.17.1 using
`FONTCONFIG_SYSROOT` at the staging root and `FONTCONFIG_FILE=/fonts.conf`.
The final font directory must have the same timestamp on installation
and after updates, including nanoseconds. This guest uses Unix time
1700000000.000000000. Rebuild for any font or Fontconfig change.
Ship the 8,208-byte cache read-only under `/usr/share/fontconfig-cache`.
The private session cache is a fallback if the packaged cache is absent.

Before drawing, cold initialization opened TTFs six times. A fresh
process read the three-face cache and opened zero TTFs. Advancing
the directory time one second invalidated the cache and brought back
six TTF opens. Restoring it returned to zero. Rendering glyphs can
still open a face. These checks use the guest libraries and user, with
no persistent writable share between WEB processes.

### Browser baseline with the complete font set

Times are guest milliseconds. The first frame ends at Qt paint and
wheel latency ends at the first verified vertical shift. Each arrow
compares the previous run with one fresh run using [fonts.conf](fonts.conf),
the extra face and the packaged index. Peak includes file charges.
The 128 MiB group limit and 96 MiB RSS stop stayed in force.

| Page | First frame | Peak MiB | First wheel shift | Second wheel shift |
| --- | ---: | ---: | ---: | ---: |
| MDN | 11745 → 2130 | 71.0 → 70.7 | 2329 → 2125 | 1500 → 1106 |
| Debian | 2623 → 1242 | 61.2 → 63.2 | 1161 → 1313 | 833 → 874 |
| Wikipedia | 6493 → 6720 | 118.6 → 120.6 | memory stop both times | — |
| Guardian | 35174 → 3815 | 99.2 → 103.4 | no shift → 2995 | — |

The local MDN and Debian runs held the captured responses and browser
settings fixed. Each wheel burst started at the top, five and twenty
seconds after the later of load end and first paint. The MDN capture
again had 44 successful requests through first frame and 24 missing
requests later. Debian served all 24. Its two shifts took 679 and
794 ms from document scroll notification to WPE buffer, then 32 and
36 ms to Qt. Each covered the whole 1260×533 surface. A fresh guest
process also verified the installed font index and matched all 14
patterns without opening any font file at initialization.

Wikipedia and the Guardian each used one approved live visit through
the guarded relay in a fresh guest. No saved responses were available
for either. Their contents and delivery can vary. The older Guardian
result also predates the 1:1 surface and pressure configuration.
The difference cannot be attributed to the font change alone.

| Live visit | Load end ms | Minimum free MiB | Names | TCP | Refused | DNS repeats |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Wikipedia | 27730 | 753.2 | 5 | 7 | 0 | 0 |
| Guardian | 6947 | 779.6 | 5 | 5 | 4 | 0 |

Wikipedia finished loading and then reached 96.35 MiB RSS during the
wheel test. The memory message with Reload appeared before any shift.
The Guardian produced a readable frame and eventually scrolled, with
a large empty area above the content. The first changed rows at 1445 ms
did not yet establish a shift. All four refusals came from the blocker.
There was no boundary violation. Internet remains outside Start.

### Sampling the Debian repaint

The comparison above uses unsampled timings. A separate offline run
sampled the WEB leader about every 3.8 ms with jitter during the two
wheel bursts. Both started at offset zero. Keep only the time between
the first positive document scroll notification and the WPE buffer
whose rows first match the shift. There were 245 and 262 samples,
respectively. Profiling extended the spans to 1011 and 1075 ms,
including 141 ms of direct sampling cost across both intervals.

A PC in the portable raster pipeline counts toward its stage. For a
math call or call stub, the link register identifies the calling stage.
This accounts for 223/245 and 230/262 samples. Each PC counts once.

| Skia raster stage | Samples | Share of 507 |
| --- | ---: | ---: |
| `store_8888` | 151 | 29.8% |
| `clamp_01` | 135 | 26.6% |
| `bilerp_clamp_8888` | 72 | 14.2% |
| `swap_rb` and `swap_rb_dst` | 46 | 9.1% |
| Other portable stages | 49 | 9.7% |
| Outside the portable pipeline | 54 | 10.7% |

Within those counts, 210 samples (41.4%) were in floating-point min
or max, including their call stubs. Only three were in the gradient
stage and ten in FreeType. The 77 ms calibration draws eight synthetic
frames. It does much less work per pixel than this full-page repaint.

The pinned armhf library has scalar `portable::` implementations for
these stages. Its bundled `src/opts/SkRasterPipeline_opts.h` uses
`fminf` and `fmaxf` in the scalar path. With `SK_ARM_HAS_NEON`
the corresponding operations use four lanes with `vminq_f32` and
`vmaxq_f32`. There is no matching NEON raster stage in this binary.
The existing Cortex-A9 platform build allows a comparison without
building Skia separately. The [paired calibration](README.md) produces
identical bytes on both paths. Its guest ratio does not predict how
fast a real Cortex-A9 will repaint a page.

### Captures for the memory and ARM comparisons

One more authorized visit to each site used the adaptive guard and
the document-browser cache to collect responses. All comparisons
below replay those responses over local HTTPS in fresh guests with
the document-viewer cache. The two live visits had different content
and cache settings from the earlier results.

| Live capture | First frame ms | Load end ms | Peak MiB | Lowest free MiB | First shift ms | Names / TCP / blocked / DNS repeats |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Wikipedia | 4,417 | 19,305 | 156.4 | 727.1 | 3,581 | 5 / 7 / 0 / 0 |
| Guardian | 6,175 | 9,236 | 123.4 | 760.6 | 3,023 | 5 / 5 / 4 / 0 |

Wikipedia grew to 176 MiB. The capture retained 37 responses. Only
28 of 75 requested resources were available for the Guardian replay,
including four scripts. Treat it as a partial page. An offline result
cannot establish the cost of missing scripts or the live site's layout.

There is no plan to add a script switch to the menu. The earlier MDN
control took 11.71 s both ways. No matched Guardian run established
a benefit from disabling scripts. The 35.17 s and 3.82 s first frames
above were both with scripts on.
