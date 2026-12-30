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
at `cbc13e6`. The Qt window and the CPU renderer use two separate processes.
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
for mode in test loss gestures; do
    bash "$S/ask.sh" "/data/browse /data/browser-root /data/desktop --$mode" </dev/null
done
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

The first stalled launches had no reason trace. The supervisor can return
zero on startup cancellation or pass through the first worker's exit status.
Two late counter reads returned `No such device` during teardown in the
earlier run. No startup failure recurred in the instrumented series. The
original cause is still unproven.

The pressure replay covers the sampled guard only. A real TV reserve,
a fixed writable disk budget, per-site storage limits, full tab restoration
and public browsing remain unverified. Internet stays out of Start.
