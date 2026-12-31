# Desktop guest study

[One page for Ken](desktop.pdf) · [Start menu](visit/menu.png) · [720p](qt720.png) · [Sharper text](qt1080.png) · [Numeric readings](readings.tsv)

Install labwc and the LXQt components on ext4 and use 720p by default.
The guest kept up with dragging at that size. Keep 1080p available for
reading. The first run exceeded 10 s, and the compressed desktop exceeded
100 MB. The [bridge notes](../bridge/README.md) describe the input, display,
sound data, memory groups and teardown on the TV kernel. The X11 and earlier
Wayland scripts preserve the comparison trials. The Qt profile uses neither
the experimental memfd shim nor an X server.

### Calibration for a later comparison

Build the static ARM binary with `bash "$S/guest-calibrate.sh"` inside
the prepared WPE scratch. It uses one thread and cached memory without
opening the display. A warm-up precedes three measured runs per test.
The guest binary SHA-256 was
`fc5e474576fc6c18823c29a7dec238810c6be7aa000afeb27fcd9954e19697a4`.

| Fixed work | Digest | Guest median elapsed µs | Guest median CPU µs |
| --- | --- | ---: | ---: |
| 384×256 integer escape times | dbb511e3 | 82674 | 81896 |
| Eight 1280×720 alpha composites with a 16 px scroll | c2f844d1 | 72207 | 72194 |
| Four 320×180 raster frames, VFPv3-D16 | 613ae27b | 65950 | 65928 |
| Same four frames, NEON | 613ae27b | 47225 | 47203 |

The last pair samples at fractional offsets, adjusts contrast, clamps,
swaps red and blue and packs pixels. Each run compares all 921,600
output bytes outside the timing interval. This small raster workload
is independent of WebKit. The emulator translates NEON instructions.

Compare identical binaries and matching digests. Divide the TV median
by the guest median separately for each workload. No TV measurement
exists yet. These ratios cannot predict network delays or GPU work.

The pinned WPE 2.54.6 armhf library uses the ARMv7 Thumb-2 assembly
interpreter. Its opcode table jumps from `op_unsigned` straight to
`llint_program_prologue`, omitting the C loop entry opcodes from
`JavaScriptCore/bytecode/BytecodeList.rb`. It also includes the sampling
profiler, which `Source/cmake/WebKitFeatures.cmake` excludes with the C
loop. The ARMv7 assembly backend remains in this source.

Home, Exit and Quick Start standby park the desktop. In Eco Mode the TV
needs to turn off. If a window stays open, the proposed Hub asks for up
to 30 seconds before closing anyway. A power cut, a crash or a forced close
can lose unsaved work.

## Desktop image

`study/prepare.sh desktop OUT`, run under `project_step.py`, writes
`desktop.squashfs`, its receipt and a checksum list from locked inputs
([build.lock](build.lock), [desktop.lock](desktop.lock),
[corepad.lock](corepad.lock), the private input
store named in [desktop-image.sh](desktop-image.sh)). It holds no owner
program and no TV startup. It includes `e2fsck` to repair the Home image.
It is 157 MiB packed (gzip) and 404 MB unpacked, and opened in 3.1 to 3.7 s in a
guest: first picture, from the mounted image with an empty file cache (the
guest's /data is in RAM, so flash reading is not in it). Two choices made that:

* gzip, not xz. xz packed the older image 43 MiB smaller, but the first
  picture took 24.3 s instead of 7.5 s.
* Mesa built without LLVM ([mesa.sh](mesa.sh), [mesa.lock](mesa.lock)):
  Alpine's version, source and patches, drawing in software only. Qt and
  labwc load Mesa at every start although the desktop draws with pixman. LLVM
  behind it cost 2.8 s of the 7.5. `mesa_lock.py` writes the lock again when
  Alpine's Mesa changes.

Terminal sessions use ssh and tmux. There is no trash: the file manager asks,
says that deleting cannot be undone, and deletes.

CorePad is rebuilt from Alpine's source with [corepad.patch](corepad.patch)
([corepad.sh](corepad.sh)). Alpine's program empties a file before it writes,
so a save onto a full Home left it empty without a word. The patched one writes
a new file and renames it over the old one. If that fails it keeps the old file,
says so and leaves the tab marked as changed. Ctrl+S now saves and
Ctrl+Shift+S is "Save As"; upstream had Ctrl+S open "Save As".

The file manager's library, libfm-qt, is rebuilt the same way with
[libfm-qt.patch](libfm-qt.patch) ([libfm-qt.sh](libfm-qt.sh),
[libfm-qt.lock](libfm-qt.lock)). Alpine's copy onto an existing file left it
empty or half written on a full Home. The patched one copies into a hidden
`.copy-*.part` file beside it and renames that over the old file once it is
complete and synced; so does a move from another file system, which removes
its source only after that. A failed copy leaves the old file and shows the
reason. A power cut can leave the hidden file behind. Renaming works on a full
Home, and the settings window says that it could not save there.

Below 20 MB free on Home, the desktop says so once when it opens and at the top
of the Start menu. Nothing watches in between. A new browser tab shows
[start.html](start.html): an address field, nothing from the network and no
list of visited pages. From there the same tab goes on to websites
([desktop-sites.h](desktop-sites.h)), but only through the relay of `lumo-desktop`.
Without it, or without the person's permission, every site is refused.
A file that is no page goes to Downloads. The network process writes it there. The
window ([browser-sites.h](browser-sites.h)) has the address field, Back,
Forward, Reload and Stop for that tab. The other pages stay offline.

Those two parts have to provide this:

* Unpack the image as the desktop root (`/data/desktop`). The session mounts
  its own `/dev`, `/proc`, `/tmp` and `/run` and makes `/home/Home` writable.
  It cannot yet start from a mounted image: it binds the root without submounts
  and needs `/home/Home` writable on the same filesystem
  (`bridge/src/session/mounts.rs`).
* Start `/usr/local/bin/lumo-session WIDTH LAYOUT VARIANT 12|24 [TZ]` as 7349
  in its own memory and freezer groups, and watch `/run/user/lumo-ready`.
* Show the headless Wayland output, pass input and serve `bridge-guest --return`.
* Answer `bridge-guest --browser`, which the Start menu's Browser entry runs.
  The helper in the image is lumo-tv's, built by [helper.sh](helper.sh) with that
  project's desktop/build.sh at the revision in desktop-image.sh.
* Place `/usr/lib/lumo-web` at `/data/lumo-extras/web` under `/data/browser-root`,
  on that folder's own filesystem (a bind mount there is not followed yet),
  and run its `launch` as `bridge/src/browser.rs` does, with users 26189 to
  26191, an app folder in `web-apps`, and `desktop/{profile,cookies,Downloads}`.
* Audio, network access and a firewall are not in the image.

`study/image-guest.sh IMAGE` under `project_step.py` checks an image in one
headless guest: it must equal a build of the checkout, and the guest runs
`browse --start` and `browse --pauses` on local pages. It needs the private
guest rig. The engine libraries are those of [engine.sha256](engine.sha256),
the TV project's one WebKit build for its Web Engine and this desktop.

`image-guest.sh IMAGE apps` opens every Start menu program and does a small
file task with keys and pointer, from the list in [desk.steps](desk.steps).
It saves screen shots to `$LUMO_GUEST_OUT`. It reports what happened and
does not decide pass or fail: look at the shots. With
`LUMO_DESK_STEPS=study/disk.steps` it moves the desktop onto ext4
([disk-init.sh](disk-init.sh)), fills Home until a user has no byte left and
tries saving, copying and the settings window there.

## Offline browser

The guest uses WPE WebKit 2.54.6 and the desktop variant of the TV launcher
at `cbc13e6` with a [desktop-only patch](launcher-watch.patch) and its
[supervisor](launcher-watch.h) applied in scratch. The Qt window and the
CPU renderer use two separate processes.
The normal web app broker stays unchanged. Rebuild with the TV project's
updated verified ARM package, headers, launcher and relay together. Update
the pinned revision and receipt hashes after review, then rerun the role,
TLS, input and memory checks before accepting an engine update.

Only generated fixtures and a private local HTTPS page are enabled. The
address label follows the verified committed URI. Save writes the main
resource to a new file in Downloads. This does not handle arbitrary links,
uploads or general sign-ins. A sample cookie persisted across two WebKit
processes. The private test CA proves local certificate validation with
a clock inside its validity window. Real certificate maintenance, time
synchronization and the open web are untested.

Pages play no video and no sound. WebKit's own switch for that leaves a trap:
`<video>` becomes an unknown element without `canPlayType()` or `play()`, but
the real `Audio()` stays, and `new Audio("beep.mp3")` aborts the page process
(code 134 in the guest). The script `no_media` in
[desktop-view.c](desktop-view.c) runs before the scripts of a page in every
frame and answers no instead. The first empty document of a frame does not get
it, so a page that uses `Audio()` from there still stops its own tab. Test page:
[media.html](media.html), opened in the guest in place of `desk`. The view
refuses frames with `srcdoc`, so its second half needs a view that allows
`about:srcdoc`.

### Replaying in scratch

Use a single private `project_step.py` with `E` set to this checkout,
`S=$E/study`, nice 15 and the headless guest rig used by `guest.sh`.
All output belongs under `TMPDIR`. These are lab components. No script
installs a desktop, a browser or a certificate on the host or TV.

* The image build uses the downloaded and verified Alpine APK cache,
  the [locked desktop](desktop.lock), Alpine ARM compiler libraries,
  the Bookworm ARM sysroot with static libseccomp, and Qt 6 headers.
  `prepare.sh`, `build.sh`, `cross.sh` and `armrust.py` produce the common
  lab tools. The guest needs the bench files, synthetic images, signed
  CPU engine release, and the bridge examples and helper binaries listed in
  `bridge-lab.sh`. Build `browser-ui` with `qtbuild.sh` and the two ARM examples
  `browse` and `roles` with `bridgebuild.sh`.
* In scratch, run `web.py "$TMPDIR/web-data"`, then `browser.py` with the
  same path, once normally and once with `--diagnostics`. Use `wpe-build.sh`
  and `BROWSER=1 bash "$S/bridge-lab.sh"` to stage a fresh browser root.
  Start `EXTRA=1 bash "$S/guest.sh"` in the background. Wait for `ready`
  before running the commands below. Stop the guest with `touch stop`
  and wait for its process before leaving the private step.
* For a separate role check stage with `ROLE_CHECK=1` too. It substitutes
  three synthetic executables under the same launcher. Run `/data/roles`
  through `ask.sh` after initializing an empty home. It checks identity,
  folder visibility, a dummy key, proc, IP socket creation, and absence
  of the Wayland transport for screen, input and clipboard protocols.
  The fixture never requests a protocol from the compositor.

```sh
bash "$S/ask.sh" '/data/busybox sh -s' <"$S/browser-init.sh"
bash "$S/ask.sh" '/data/busybox sh -s' <"$S/browser-load.sh" >load.log
python3 -B "$S/browser-results.py" <load.log
for mode in test loss gestures edit-escape edit-cut edit-limit burst edit-click edit-keys; do
    bash "$S/ask.sh" "/data/browse /data/browser-root /data/desktop --$mode" </dev/null
done
```

The edit replays use a virtual keyboard and mouse and count colored pixels
on the guest panel. A failed check leaves the last phase in `browser-check`
in the disposable Home. The wire test needs no display or guest. Run it
in the same private scratch with the host's Qt 6 development files.

```sh
c++ -std=c++17 -fPIC -Wall -Wextra -O1 "$S/browser-wire-test.cpp" \
    $(pkg-config --cflags --libs Qt6Gui Qt6Core) -o "$TMPDIR/browser-wire-test"
"$TMPDIR/browser-wire-test"
```

The first version reused the 1280×600 test surface for every window.
Qt fitted it into 1137×533 pixels inside a 1260×533 page area.
Qt now sends the actual area, limited to the 1920×1080 display.
After each resize it waits 150 ms for the last change. A guest probe
issued four 25 ms changes. The initial full frame was 1260×533, followed
by one new surface at the settled 917×415 size. Both tabs painted there.
Qt uses a 1:1 image and matching input coordinates. WPE waits for the
last reader acknowledgment before replacing a file, then supplies a
complete first rectangle. The wire check covers odd widths, the bottom
right pixel, stale dimensions, oversized requests and truncated files.

For the HTTPS test stage Alpine's verified ARM OpenSSL in
`tls-extra/usr/bin/`, run `https-stage.sh` in the same private step,
then `browser-tls.sh`. The server joins only its tab's loopback.
No physical TV, host sound, host input or public network is used.

### Guest evidence on December 30

| Check | Result |
| --- | --- |
| Two CPU load tasks on four guest cores | All 10 starts opened, painted and closed two tabs. Both task counters advanced throughout. Median 9.94 s for the entire cycle, range 7.17 to 12.46 s. |
| [Runaway page](visit/browser-full.png) | The 4 MiB allocation loop peaked at 110,964,736 bytes. The guard stopped that tab. The other tab scrolled and Reload painted a fresh page. No generic failure paint. An inserted failure paint made the checker reject the log. |
| [Tab loss](visit/browser-dead.png) and [broker loss](visit/browser-lost.png) | A stopped tab leaves the other usable. A lost broker displays a message and closes the window. |
| [Two tabs](visit/browser.png) and text input | A persistent virtual keyboard opened the second tab. Address typing stayed in the toolbar. Copy, Delete and Paste restored the sample. A 2 × 20 cursor transferred 160 bytes. |
| [Local HTTPS](visit/browser-tls.png) | A generated site preference returned after a fresh process started. |
| Offline isolation | The guest, desktop and two live tabs had four distinct network namespace IDs. In each restricted namespace there is no IPv4 route, only loopback exists as a usable interface. The kernel may list an inactive `sit0` tunnel. Startup rejects it if up and rejects any other extra interface. |

The third exact Escape replay reproduced a stall on the second load.
The relay logged 59 refusals. The web worker exited normally with 0
and the view exited with 19 before commit or paint. The launcher reaped
them at 1 and 9 ms respectively. No stop was pending. The network worker
was still outstanding at 500 ms. The launcher returned the first status,
masking the view failure. The [proposed launcher change](launcher-return.patch)
waits up to 500 ms for the view when a helper exits first. It changes
diagnostics only. The desktop uses the role monitor instead.

### Network worker loss

The [pinned source](https://deb.debian.org/debian/pool/main/w/wpewebkit/wpewebkit_2.54.6.orig.tar.xz)
delays starting WEB until the first load and keeps that process until a
provisional load commits. Automatic prewarming starts off. The view sets
cookie persistence and tracking policy, creates its view and loads the
fixture. NET initialization is asynchronous. Its six-second responsiveness
check starts only after NET acknowledges initialization. Holding either
worker for 2.2 s at startup under load still produced both paints.

Closing the initial NET IPC in a private control reproduced 59 refusals,
all NET. WEB asked the view 30 times. The view tried twice per request
and the launcher had supplied one NET. After the last empty reply, WPE
exited WEB with 0 and the view exited with 19 seven milliseconds later.
See `WebProcess.cpp` lines 1355–1394, `WebsiteDataStore.cpp` 1838–1869
and `NetworkProcessProxy.cpp` 132, 249–251 and 329–357. The spontaneous
failure had no role labels. A later [30-start replay](net-starts.md)
captured WebKit's watchdog firing while NET was still alive.

The supervisor now stops on the first duplicate NET request with 82.
Its logs contain fixed role events, sequence, elapsed time and codes.
EOF records concern the relay and worker lifetime sockets. The launcher
cannot see the contents of WebKit IPC. The broker reaps the old group
before offering a single retry. Qt declines if it received any frame.
Only the saved fixture GET is eligible. There is no POST data path.

For this check only, use `wpe-build.sh --net-loss-fixture` before staging
a disposable guest. After initialization run
`bash "$S/ask.sh" '/data/busybox sh -s' <"$S/browser-net-loss.sh"`.
The regular build contains no trigger. Before paint the guest reopened
once with no failed paint. A second loss stopped it. After paint the old
launcher returned an unexplained 0. Manual Reload worked both before and
after the change. The new monitor reported NET loss and no auto-retry.

### Changing sites

The launcher grants a second WEB in the same tab for a provisional
navigation or a prewarmed spare. It calls the same sandbox setup, waits
for readiness and passes only that worker's rendezvous to the relay.
NET and the view keep a single slot each. The view sends a one-byte
same-page or replacement notice on commit. The launcher owns all PIDs.
It kills a former worker that lingers two seconds after replacement.

WebKit keeps the process of a page that never arrived. It also asks for a spare
while a slow page is on its way. A third request is therefore either for the next
address or for a spare, and the view's two other notices tell which: one before a
navigation begins and one when its load has started. For the next address the
launcher gives up the page before it and kills that worker after half a second.
Without this rule the next address after a refused one ended the tab with 83. A
spare waits as long as the slow page takes. Navigations of frames look the same as
those of the page. In the worst case one ends a load that has just begun, never
the tab. A request that waits for the end of a worker fails with 83 after four
seconds.

It takes a successful reap to free a slot. In the simulated clock test
a request arrives at retirement, the kill fires at 2,000 ms and reaping
at 2,300 ms releases the slot. If no exit arrives it fails at 4,000 ms.

In WPE 2.54.6, `WebPageProxy.cpp` initializes the page ID at construction
and replaces it when a provisional page takes over. This check assumes
one view and one candidate. Recheck this invariant with each engine update.
`WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER` excludes the process cache in
`WebProcessCache.cpp`. WPE's page cache is also disabled. Process swapping
and automatic prewarming remain enabled.

Run the link replay in the initialized private guest with the HTTPS
dependencies above. It gives the network worker two names on its own
loopback and allows only the specified fixture navigation sequence.
The normal browser still accepts only its original fixture URLs.

```sh
bash "$S/build-links.sh"
bash "$S/ask.sh" '/data/browse /data/browser-root /data/desktop --https &&
    /data/busybox cat /data/desktop/home/Home/browser-check' </dev/null >links.log 2>&1
python3 -B "$S/link-results.py" <links.log
```

The original launcher refused a second WEB on the first cross-site
click. For this negative control, stage with `build-links.sh --one`
instead. Expect one refusal with 83 and no second site paint.
The two-slot replay painted ten alternating links, an HTTP 302 across
sites, a link clicked before the new document finished, and Reload.
The first page used the heavy 72-image fixture. Measurements include
the view, both WEB workers, network and file cache in one group.

| Replay | Former WEB exit after commit | Waits through grant | First pair overlap | Peak tab charge during overlap |
| --- | --- | --- | --- | --- |
| Initial trial | 19–894 ms | 909, 316, 335 ms | 1,467 ms | 80,064,512 bytes |
| 3739dbc | 21–1,796 ms | 1,805, 121, 137 ms | 2,328 ms | 79,962,112 bytes |

Overlap begins when the launcher starts the new worker. The two-second
retirement timer starts later, at commit. The 128 MiB limit stayed
unchanged.

The first single-page load in the new guest and two repeats used
identical launcher, relay, view, engine and initial content. Here are the
samples with the largest charge for that first tab, before any site change.

| File cache | Charged MiB | RSS plus separately reported shmem MiB | Remaining charge MiB |
| --- | ---: | ---: | ---: |
| Cold | 127.39 | 26.81 | 100.58 |
| Warm, isolation replay | 38.88 | 26.83 | 12.05 |
| Warm, navigation replay | 38.84 | 26.85 | 11.99 |

The cold excess was about 88.5 MiB. It disappeared on the next load
while the program's own memory changed by less than 0.05 MiB. This is
consistent with first reads of the engine libraries. The kernel can
reclaim clean file pages under pressure. This peak alone gives no
reason to increase the cap. Subtracting RSS is an estimate. The
remaining charge also includes tmpfs pages when 3.10 omits shmem
from `memory.stat`, plus accounting granularity. The guest test does
not establish a cold-start reserve for arbitrary sites.

### Worker isolation

Stage with `bash "$S/build-links.sh" --isolate` and run
`bash "$S/ask.sh" '/data/busybox sh -s' <"$S/isolation-visit.sh"`.
This holds an active page and the prewarmed worker in the same tab.
Both ran as 26190 under the same memory group with zero capabilities
and seccomp filtering. Their PID, mount, IPC and network namespaces
were distinct. Each private proc showed only its reaper and itself.
This leaves no sibling PID for signals or a sibling entry for
`/proc/PID/mem`. The pinned allowlist omits `ptrace`,
`process_vm_readv` and `process_vm_writev`. The launcher checks filter
mode before handing out either slot.

The [guest check](worker-isolation.sh) compares namespace IDs across
the outer and inner proc mounts. On this kernel the mounts have distinct
device numbers even for the same namespace. The only writable filesystems
were private tmpfs mounts. System libraries and binaries are read-only.
The snapshot found no shared writable regular file via open descriptors
or file mappings. Two helper processes inheriting the same unlinked
writable file made the checker reject the pair. It also rejected
substituting matching PID namespace IDs and extra visible processes.
The inspected spare took over on the next link. These checks cover
kernel isolation and metadata at the barrier, not every instant of a visit.

For deterministic timer checks, extract `ipc.h` from
`cbc13e6:web/runtime/ipc.h` in the TV checkout into private scratch.
With the host libseccomp headers available, run in scratch

```sh
clang -std=gnu11 -DLUMO_DESKTOP -Wall -Wextra -Werror -Wno-unused-parameter \
    -Wno-unused-function -I. "$S/launcher-watch-test.c" -o check-watch
./check-watch
```

### Regression controls

| Replay | Before | After |
| --- | --- | --- |
| Escape | A finished form became `stopped`. | The page handled Escape and kept its value. |
| Cut | Select All and Undo worked. Desktop Paste could not restore the cut selection. | The desktop owned the text before deletion. Undo and Paste both restored it. |
| Clipboard size | A selection of 32,768 accented characters failed to paste. | All 65,536 UTF-8 bytes returned. A 65,537-byte cut showed the warning and kept the field intact. The wire test also checks the paste boundary. |
| Kernel memory stop | The web worker exited 137, followed by the view with 19 and NET with 0. The tab showed a generic failure. | The 3.10 memory event selected the memory message directly. The other tab scrolled and Reload worked. |
| Double click | Two clicks left the word unselected. | One click left it unselected. Two selected the whole word. |
| Keyboard | Shift+Tab left focus on the second field. | Focus moved backwards. Uppercase A received its matching release after Shift went up. Ctrl+L released a held B when focus moved to the address line. |

The burst replay gives only the test tab an 80 MiB hard limit. The usual
96 MiB sampled threshold cannot fire there. During the last 45,753 µs
before observing the event, sampled RSS rose from 57,606,144 to 74,444,800
bytes. The kernel charged 83,886,080 bytes at peak. These are guest timings.

### Adaptive memory replay

In a new guest with the matching owner, view and toolbar, run
`/data/browse /data/browser-root /data/desktop --grow`. This requires
enough free space for the whole growth sequence. It fails if the selected
page never reaches the maximum, even if the pressure message appears.
The separate `--pressure` and `--burst` controls keep their fixed limits.

With two tabs open, the first went to sleep. The second grew in eight
16 MiB steps from 128 to 256 MiB. Its RSS stop followed from 96 to
224 MiB. The last step saw 727.4 MiB free. The owner requested cache
relief before showing the memory message. The tab peaked at 258,027,520
bytes. Reopening the first tab loaded a fresh generation and the picture
changed on scroll. Reload on the stopped tab reached Ready.

The [admission tests](../bridge/src/browser/budget.rs) cover a rejected
step 1 KiB below the reserve, including unspent capacity, an ineligible
background tab, missing MemFree and recovery during the grace period.
The 250 MiB reserve can prevent a new launch or a growth step. No
software check here reserves physical RAM against other kernel clients.

### File cache and real shortages

Use a separate disposable 3.10 ARM guest per case, with no swap. Build
`cache-load.c` as a static ARM executable in scratch and stage it at
`/data/cache-load`. After `browser-init.sh`, run for example
`bash "$S/ask.sh" '/data/busybox sh -s dirty' <"$S/cache-check.sh"`.
The helper reads 800 MiB from an unlinked sparse ext4 file. This exercises
the file cache without timing a physical USB drive. The writer overwrites
a second unlinked 160 MiB file at up to 12.5 MiB/s outside the desktop
group. In `dirty` it starts before the browser, in `late` nine seconds
after priming. Both keep writing through the pressure page.

| Guest case | Lowest MemFree MiB | Lowest estimate MiB | Peak Dirty + Writeback MiB | Step median / max ms |
| --- | ---: | ---: | ---: | ---: |
| clean | 44.25 | 396.73 | 0.27 | 0.98 / 1.64 |
| dirty, writer first | 44.61 | 384.95 | 9.95 | 0.90 / 1.25 |
| late, window first | 45.02 | 393.63 | 9.56 | 1.11 / 2.37 |

The minima are independent samples in the owner loop. Step time covers
sampling, setting and verifying the new limit. Later page faults and
reclaim can cost more. In each row all eight steps ran, the page scrolled,
the owner put it to sleep to open a second tab, and that tab scrolled too.
No kernel kills appeared. The bounded page holds 168 MiB of touched arrays.
An initial 152 MiB trial reached only a 240 MiB cap and failed the check.
The writer did not push headroom below admission in these runs. A separate
test deducts 20 MiB dirty and 12 MiB in writeback at the admission boundary.
That changes the estimate from 393 to 377 MiB and rules out a 378 MiB launch.

The `anon` case touched 706,296 KiB of anonymous memory outside the
desktop after the first page reached Ready. The owner's lowest MemFree
was 164.69 MiB and its lowest estimate was 207.52 MiB. The guard requested
relief, then ended the tab after its grace period. The second request got
the memory message before launching a worker. No growth step ran and no
kernel kill was logged. LowFree went from 150,204 to a minimum of 137,788
KiB. Page tables peaked at 4,372 KiB and slab at 15,168 KiB across the
whole guest, including the allocator.

The TV session supplied these separate snapshots. Low watermarks were
1,280 Normal and 1,859 HighMem pages at 4 KiB, also seen in the guest.

| TV state | MemFree KiB | File credit KiB | Estimate KiB | LowFree KiB |
| --- | ---: | ---: | ---: | ---: |
| Asleep, uptime 7,095 s | 779,600 | 26,048 | 805,648 | 99,732 |
| 62 s after start | 851,280 | 22,952 | 874,232 | 101,352 |
| Awake on HDMI-5 | 818,316 | 25,918 | 844,234 | 100,132 |

The snapshots do not establish the file credit after a film or copy.
HighMem cannot cover all kernel allocations. Record LowFree alongside
headroom, especially when opening sockets and growing page tables.

A real TV reserve, a fixed writable disk budget, per-site storage limits,
full tab restoration and public browsing remain unverified. Internet stays
out of Start.

### Recovering the first Wayland frame

The original writer-first warning `QWaylandShmBuffer: failed: No error`
remains unexplained. That run had no syscall trace. In Qt 6.12.1 the
warning covers opening the file and resizing it. The backing store has
no local size guard but the configure path bounds each dimension below
by one. A zero-byte mapping failure has a different diagnostic.

The ten-start investigation stopped without a repeat. Six writer-first
starts succeeded. The writer was already on ext4 outside the desktop
group. Qt used a temporary file under `/run/user` on private tmpfs.
At a successful resize it had 610,752 KiB available. The nearest group
sample, 3.94 ms away, showed 123.38/204 MiB in the workspace and
124.00/460 MiB in the parent. Both failure counters stayed zero.

Without a writer, delaying configure by 1.3 s still gave 1280×634 with
a 5,120-byte stride. From the surface configure, Qt requested this size
at 1.28 ms. At 2.04 ms `ftruncate` succeeded for 3,248,128 bytes
(return 0, recorded errno 0). The first paint followed at 18.29 ms.
The compositor observed the acknowledgement at 99.09 ms and the
buffer at 99.50 ms. These timings cannot reconstruct the original failure.

The toolbar checks for an inactive painter. Independently it requests
a frame callback on its own surface at Qt's first exposed configure.
Two seconds without that callback triggers the same recovery. Wayland
can withhold callbacks for obscured surfaces, so a timeout alone cannot
prove allocation failure. A minimized or hidden window is left alone.
The QPA surface lookup depends on the pinned Qt version. When upgrading
Qt, check both the initial callback and the remap. Only Qt owns the
Wayland connection. The page and network processes have none.

In a disposable guest, build [wayland-buffer-test.c](wayland-buffer-test.c)
as an ARM musl shared library. Set `LD_PRELOAD` just on the test
`browser-ui` command for `--start`. It returned ENOSPC on the first
3,248,128-byte resize. One remap gave a frame callback and two Ready
tabs, each still generation one. In a separate test build the callback
listener ignored its first two notifications. The first timeout remapped
once. The second displayed “The browser could not draw its window.”
Only selecting Retry allowed another attempt, which reached both Ready
markers. These checks cover a failure that returns to Qt's event loop.
They cannot recover a crash inside Qt.

The unfrozen owner now times each window generation from the later of
configure and the last return to the desktop. A hidden thaw cannot time
out. The focused test passed with `cargo test --offline --locked --example
browse first_frame_needs_two_continuous_seconds_on_screen` in `bridge`.
The two-pause
guest check passed on December 30: `browse --pauses` froze the desktop twice
for 2.2 s while the first frame was due. Both tabs then opened and closed,
and the toolbar logged only `window-frame=received`.

### Offline comparison handoff

One ARM guest per row. Times are wall / WEB main CPU in ms. Peak is the
whole tab in MiB. LowFree is the minimum in KiB. Both pressure hints
used the same growing outer limit.

| Saved page | Relief MiB | First paint | Load end wall | First wheel | Peak | LowFree |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Wikipedia | 42/56 | 5473 / 4870 | 25653 | 507 / 490 | 111.8 | 136140 |
| Wikipedia | 96/160 | 4480 / 4180 | 15153 | 535 / 480 | 109.7 | 136180 |
| Guardian | 42/56 | 4808 / 4320 | 33951 | 6307 / 5940* | 95.4 | 136004 |
| Guardian | 96/160 | 3793 / 3470 | 26654 | 3667 / 3480 | 99.3 | 136008 |

Wikipedia served 37/37 in both runs. Guardian is partial with 42 hits
and 85 / 97 misses. *The first subsequent frame after a scroll notification
fell outside row matching. The other three shifts were verified.

Decision, provisional after two pages: 96/160 MiB. This is what the view
already sets when the owner sends the 256 MiB hint. A tab hinted 128 MiB
keeps 42/56. The outer memory guard is unchanged. Keep LowFree diagnostic
pending measurements of Normal-zone pressure on the TV. A 64 MiB floor would reject the successful
clean-cache case even though total MemFree reached only 44 MiB.

Private inputs in `/var/tmp/lumo-e6-replay.HXr9UXOp` (65 MiB on disk,
mode 0700) are Debian `capb2`, Wikipedia `capc4`, MDN `capd3`, Guardian
`cape3` and the four WPE 2.54.6 platform files in `neon-libs`. No new
public visits. To restore the inputs and verify the build, run this in
this checkout, with `TMPDIR` set to a new private folder that is removed
afterwards

```sh
bash -ec '
  src=/var/tmp/lumo-e6-replay.HXr9UXOp
  lock="$PWD/../lumo-tv/web/gpu/tests/wpe-build/platform.sha256"
  mkdir -m700 "$TMPDIR/trace"
  cp -a "$src"/. "$TMPDIR/trace/"
  (cd "$TMPDIR/trace/neon-libs" && sha256sum -c "$lock")
  cd "$TMPDIR"
  exec bash'
```

The desktop browser uses the NEON engine build. It drew identical pixels
and was faster in the paired run (47.23 against 65.95 ms). Guest ratios do
not predict a real Cortex-A9, so the figure for the whole browser will be
measured on the TV.
