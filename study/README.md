# Desktop guest study

[One page for Ken](desktop.pdf) · [Start menu](visit/menu.png) · [720p](qt720.png) · [Sharper text](qt1080.png) · [Numeric readings](readings.tsv)

Install labwc and the LXQt components on ext4 and use 720p by default.
The guest kept up with dragging at that size. Keep 1080p available for
reading. The first run exceeded 10 s, and the compressed desktop exceeded
100 MB. The [bridge notes](../bridge/README.md) describe the input, display,
sound data, memory groups and teardown on the TV kernel. The X11 and earlier
Wayland scripts preserve the comparison trials. The Qt profile uses neither
the experimental memfd shim nor an X server.

Home, Exit and Quick Start standby park the desktop. In Eco Mode the TV
needs to turn off. If a window stays open, the proposed Hub asks for up
to 30 seconds before closing anyway. A power cut, a crash or a forced close
can lose unsaved work.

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
failure had no role labels. Its original trigger remains unknown.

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

A real TV reserve, a fixed writable disk budget, per-site storage limits,
full tab restoration
and public browsing remain unverified. Internet stays out of Start.
