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
2. Keep `RemoteExit::new(&session)` in the parent's remote listener. Route
   physical remote key-down events from Base to `remote_down` and authenticated
   remote keypresses to `remote_press`. Home and Exit request teardown on the
   supervisor socket independently of desktop activity. Wait for the child
   and release the old channel before starting a new visit.
3. Inside the unprivileged session, start labwc with the headless backend,
   pixman and one output. Close inherited input, output and any sound FD for
   all unrelated children. The bridge alone uses the control stream on stdin
   and stdout. Connect with `Bridge::with_layout("de", "nodeadkeys")` for that
   keyboard layout, or set XKB_DEFAULT_LAYOUT and XKB_DEFAULT_VARIANT before
   `Bridge::connect()`. The default is US. Give the result to `channel::serve`.
4. Attach `channel::Control` to `Session::channel()` on a worker. Forward
   `Input` reports for one logical seat, including keyboard Home. Merge
   devices before sending and cancel when reports are lost. The compositor
   draws the cursor. Sub-notch wheel steps accumulate and Wayland clients
   own key repeat. Game controllers are ignored. Never log reports.
5. Poll for updates. Read the damaged rows into Base's ordinary memory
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
