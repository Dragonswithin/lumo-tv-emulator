# ARM desktop bridge

This library is an emulator study. It contains no TV driver or audio sink.
The only Cargo dependency is libc. The desktop client also links Alpine's
libxkbcommon and needs xkeyboard-config. Its Wayland transport uses the
local socket directly. It binds one output, one seat, wl_shm, wlroots
screencopy v3, virtual pointer v1 and virtual keyboard v1.

## Ownership

1. The trusted launcher calls `session::supervise()` first, before starting
   threads. Give `Session::spawn` a verified desktop root, a memory budget
   and a fixed startup command. Only the launcher chooses the root and
   command. The guest's Linux 3.10 memory controller enforces the budget.
2. Keep `RemoteExit::new(&session)` in the parent's remote listener. A
   physical Home or Exit or an authenticated remote press hides the layer
   immediately. Drop physical device grabs and the sound grant in Base. Do
   the same on Quick Start standby. Have the seat worker call
   `session.park(&mut keys)`. It releases the virtual keys, cancels any drag,
   synchronizes with labwc, and freezes the private cgroup. The monitor
   remains outside that group. The card now reads **Open**. Keep the last
   complete image in Base across idle waits. On return call `resume()` and
   redisplay that image, or use `retained()` if the receiver still holds it.
   Check visibility again when presenting on Base's display thread.
3. Inside the unprivileged session, start labwc with the headless backend,
   pixman and one output. Close inherited input, output and any sound FD for
   all unrelated children. The bridge alone uses the control stream on stdin
   and stdout. Connect with `Bridge::with_layout("de", "nodeadkeys")` for that
   keyboard layout, or set XKB_DEFAULT_LAYOUT and XKB_DEFAULT_VARIANT before
   `Bridge::connect()`. The default is US. Give the result to `channel::serve`.
4. Call `channel::Control::for_session(&session)?.split()` once. Give the
   sender to the input worker and the receiver to the frame worker. Forward
   `Input` reports for one logical seat, including keyboard Home. Merge
   devices before sending and cancel when reports are lost. The compositor
   draws the cursor. Sub-notch wheel steps accumulate and Wayland clients
   own key repeat. Game controllers are ignored. Never log reports.
5. Poll for unsolicited updates. The next poll acknowledges the last image. Read the damaged rows into Base's ordinary memory
   before polling again. Every accepted output is 1,920 × 1,080 opaque
   A8R8G8B8. A 720p source scales by nearest neighbour. The first frame
   covers the screen. Later rectangles include compositor repaints. This
   saves work after screencopy, which still supplies a whole image.
   The parent receives an unlinked read-only file descriptor and reads at
   checked offsets. A short file causes an error. On transport failure,
   discard the whole session. Reconnect after an output mode change.
6. Only with a sound grant, `Session::with_pcm` also returns a receiver.
   The chosen producer can write stereo signed little-endian 16-bit frames
   at 48 kHz to DESKTOP_PCM_FD. The owner consumes the blocks and drops the
   receiver when the grant ends. No hardware device is passed through.

## Leaving a desktop

Home, Exit and Quick Start pause the desktop. The next visit resumes it.
SSH can time out while paused. A mosh session using tmux on the server can
survive a disconnect. A crash or power cut can lose unsaved work.

**Return to Hub** asks windows to close while you can still see their dialogs.
Cancel in the editor to keep working. For an update or another app, Base
asks in the background and allows two seconds. If a window stays open,
**Open Desktop** is selected. **Close Anyway** discards unsaved changes.
An unattended update waits. In Eco Mode the TV closes the desktop and
powers off after 30 seconds unless you respond.

Register `session.notification()` in the owner event loop, also in Quick
Start. On readiness check `pressure_pending(Duration::ZERO)`. Handle a
current request with `ask_end` on the seat worker before starting the new
app. A missing or late reply never counts as a successful close. Pass the
returned prompt, its help text and default selection to Base. Use
`Prompt::timeout` on its timer. Only an empty desktop or an explicit discard
permits teardown. Reap the monitor before starting another session.
The supervisor thaws before killing and recovers abandoned frozen groups
at the next start. The trusted launcher and monitor must outlive the work.
A hard kill of both still needs the next launch to reclaim a frozen group.

Use `reserve(mib)` to account for the next app before starting it. The guard
keeps a 250 MiB margin. Both the parked session and browser use the same
[headroom estimate](src/session/memory.rs) on Linux 3.10. Start with
`MemFree`. From the sum of the two file LRUs deduct Dirty, Writeback
and Mapped. Take half of the remainder, subtract all zone low watermarks
in bytes, and credit only a positive result. This avoids promising pages
that may require disk writes or be in active use. There is no separate
credit for shmem, tmpfs, decoder buffers or unevictable pages. Incomplete
or inconsistent inputs leave only `MemFree`. An invalid free counter
blocks a new reservation.

The TV measurements in
`lumo-tv/docs/changes/player-install.md` report 9,712 KiB RSS in a 1080p24
sample and a 15,008 KiB photo peak. These exclude Base's decoder allocations.
`lumo-tv/docs/roadmap.md` reports 150–200 MB for a web app and one 360 MB
photo peak including shared pages. The guest replay simulates an incoming
app reservation. It does not reproduce a whole-TV low memory event.

## Process budget and filter

The session enters the memory cgroup with oom_score_adj 500. This biases
the kernel toward a desktop process under pressure. No OOM score guarantees
survival under a system-wide shortage. The guest control uses a bounded
allocator under a separate 32 MiB hard limit. The launcher, display owner,
sound and network processes stay outside the desktop group.

After setting no_new_privs, the launcher installs the inherited ARM
seccomp filter before dropping privileges. It denies tracing and cross-process
memory operations, namespace creation and entry, mounts, keyrings, performance
events, module loading, kexec, reboot and swap changes. Only local, IPv4
and IPv6 socket families are allowed. No netlink exception is required.
The normal desktop has a new network namespace with no configured links.
Only the private test fixture brings up its isolated loopback.

The ARM `transport` example runs a disposable root sshd outside the filtered
desktop. Only this fixture joins the new, route-free network namespace and
brings up loopback. It checks the namespace inode and interface list first.
The guest kernel ignores devpts `newinstance`, so the two mounts share
terminal numbers. Server shells run as 7350 and desktop clients as 7349.
Only fresh public keys cross a directory pinned at both ends. The roots,
private keys and known-hosts file are disposable. No host SSH configuration
or agent is used. In QTerminal the guest tests verified key login, typing
and a resize, reattaching to the same tmux pane after dropping SSH, and
mosh resuming the same program after a three-second desktop freeze.

## Focused checks

Build in private project_step scratch with Cargo offline. To cross-link for
ARMv7 musl, supply the matching Alpine library search path. In a disposable
guest with a running desktop, `guest test.ppm 60` exercises the direct Rust
API. For the process boundary, install the guest example inside the staged
root as `/usr/local/bin/bridge-guest`. Run the parent example in the outer
guest with that root as its argument. It uses a generated background, tests
the shared image and sends a synthetic remote Home. The session example
checks privilege dropping, cancellation, session cleanup and a PCM pair.
The launcher tests require the emulator's private guest. Never run them
against the host's own mounts or the TV.

## Offline browser trial

The [ARM example](examples/browse.rs) owns the desktop and the lifetimes of
up to two live WebKit instances across three tab slots. Only the desktop user
runs Qt and connects to labwc. The [tab guard](src/browser.rs) starts a
separate desktop build of Lumo's launcher. The view, web and network users
are 26189, 26190 and 26191. Each instance has its own mounts and loopback.
No role has a route to another machine or to services on the outer guest.
The [network namespace check](src/offline.rs) requires a new namespace,
an initially down loopback and no other usable interfaces. Only the
synthetic HTTPS fixture brings up its own loopback. The `--test` replay
checks four distinct namespaces with both tabs live.

The 460 MiB session cap splits into 204 MiB for the workspace and 256 MiB
for the browser. Each new live tab starts with 128 MiB. Admission requires
enough estimated headroom for 250 MiB plus the new reservation and any unused part of
the sibling's limit. A visible tab can claim 16 MiB at a time up to the
browser cap. Each step requires another reserve check after putting the
background tab to sleep. Opening another tab sleeps an expanded page first.
Sleeping retires the old processes. Selecting the tab loads its address again.

Every 50 ms the watcher checks the page's RSS plus shared memory where
available. At 48 MiB below the current limit, or below 266 MiB estimated, the
owner retires background work before trying to grow the selected tab or
asking WebKit to clear its memory cache. The stop threshold tracks the
limit 32 MiB below it, from 96 to 224 MiB. Above that threshold or below
250 MiB estimated there is up to 1.25 s to recover. With only 16 MiB of
headroom left the watcher stops the tab immediately.
Linux 3.10 can charge pages that are absent from this statistic. In one
control the kernel reached the cap with only 112 MiB visible to the sampler.
Each tab also registers an eventfd with `memory.oom_control` before any
worker starts. The broker checks readiness on exit before releasing the
group. This order matters because removing the group can also signal it.
An explicit close or stop retires the tab without reporting a failure.
File cache counts toward the hard cap. The reserve is checked at admission
and on each sample. Other activity can consume free pages between checks.

### Messages and ownership

* Qt requests open, activate, close or stop with four bytes on the session
  stream. The broker replies with a slot, generation and four-byte status.
  Only LIVE passes a descriptor. The broker drains up to 32 queued commands
  before checking exits so a closed tab's EOF does not race its Close command.
* Before passing the private socket to Qt, the guard queues a little-endian
  32-bit WebKit budget hint. The view checks it before creating its context.
  Qt and the view then exchange bounded packets on the same socket.
  The view passes one read-only, unlinked frame file. Qt validates sizes,
  reads the changed rows with `pread` and acknowledges the sequence before
  the view writes again. WPE still compares whole image rows. A 160-byte
  cursor transfer measures the copy across this boundary only.
* A missing page socket retires input. The last picture remains until FULL,
  DEAD, NLOS or SLEP identifies the outcome. An explicit Stop or Reload still works.
  If the broker goes away, the window displays a message and exits. The other
  open tabs retain independent workers when just one page fails.
* A lost NET worker stops the tab. A single retry is available only for an
  unpainted fixture GET. The broker reaps the old group first. Replay carries
  the saved initial address only. The view reports 76 for toolbar EOF.
* A tab keeps one view and one network worker through a site change. The
  launcher grants at most two WEB workers, including any prewarmed spare.
  Both share the existing tab memory limit. Only a commit that changes the
  WPE page ID can retire the previous worker.

See the [guest replay and limits](../study/README.md) for the checks,
synthetic workloads and which parts still need work before public browsing.
