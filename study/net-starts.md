# WPE network startup in the ARM guest

The fixture uses generated desktop pages, with no IPv4 route and only
loopback available in each tab. There is no HTTPS navigation here. A
start creates the desktop, paints one tab, opens and paints a second,
returns to the first and closes both. A cold start here means fresh
processes. Filesystem pages can remain in the kernel cache. The desktop
and tab memory limits and the single retry are unchanged.

In private study scratch, after the regular browser staging, run
`bash "$S/net-stage.sh"` before imaging the guest. Start the headless
guest, run `browser-init.sh` once via `ask.sh`, then run
`bash "$S/net-observe.sh" 1 >starts` with no load task or builds.
Summarize with `python3 -B "$S/net-results.py" <starts`. The observer
follows the two tab groups, checks the launcher's ancestry and the
worker executable, and reads CPU ticks and leader context switches at
50 ms intervals. It emits no page text. The guest kernel provides
100 Hz process ticks and no scheduler runtime statistics. A plateau
with a sleeping leader can include short bursts on other threads.

## Timing markers

The pinned [WPE 2.54.6 source](https://deb.debian.org/debian/pool/main/w/wpewebkit/wpewebkit_2.54.6.orig.tar.xz)
places the initialization marker at the end of
`NetworkProcess/NetworkProcess.cpp` lines 319–385 in `Source/WebKit`.
Scope exit invokes the completion handler. The launcher timestamps
receipt of this marker. The exact acknowledgment time is private to
WebKit. In `UIProcess/Network/NetworkProcessProxy.cpp` lines 132,
180–185, 249–252 and 331–365 the timer is six seconds. It guards
creation of the connection for WEB. An early request waits for the
initialization callback before timing starts, as shown in
`UIProcess/AuxiliaryProcessProxy.cpp` lines 592–611. On timeout the
view logs `net-watchdog` before requesting termination.

The helper in `web/runtime/relay.c` at TV revision `cbc13e6` transfers
a single open descriptor in a checked eight-byte message. Both the
handoff and WebKit link use Unix sequence packets. The helper closes
its descriptor immediately. From then on WebKit communicates directly
with NET. The helper waits for EOF on a separate lifetime socket. Its
watch socket connects to the supervisor. The SOCKS relay examined in
[the network study](network.md) never carries this IPC.

## Thirty consecutive starts

All 30 starts completed both paints in 6.318–16.389 guest seconds
including close. Median was 7.407 s. One of 60 first attempts failed
(1.7% of tabs, one affected desktop start). The automatic retry succeeded.
Across the 60 successful attempts the interval from the initialization
marker to connection handoff was 10–61 ms, median 20 ms.

Start 6, second tab, was the only loss. The view asked for the WEB
connection 129 ms before the initialization marker. NET never logged
entry into `createNetworkConnectionToWebProcess`. At +6,007 ms the
view logged the watchdog, an empty connection identifier and then
helper-side EOF in that order, all within the same millisecond. At
+6,014 ms the launcher rejected the duplicate NET request with 82.
At +6,514 ms the NET sandbox was still alive. Neither an exit code
nor a signal from NET preceded teardown. The 82 belongs to the launcher.

For 5,934 ms before the watchdog, consecutive observations showed NET
at 31 user ticks and six system ticks with 75 leader context switches.
The leader slept throughout those samples. There was no interval of
consecutive runnable samples without progress. The observer's worst wake
delay on that start was 1 ms. This supplies evidence of the watchdog
and a stalled handoff. It gives no evidence of CPU starvation.

## Locating the stall

Use the same private guest, after the rate test. No part of the following
diagnostic is enabled in the ordinary browser.

1. Stage with `bash "$S/net-hop-stage.sh" --net-control` and run
   `bash "$S/net-observe.sh" 1 1`. This checks the instruments on the
   normal path at +100 and +300 ms.
2. Stage with `--net-hops` for +3,000 and +5,500 ms. Repeat isolated
   starts until the first loss or the agreed time and attempt limits.
   The supervisor uses its existing poll deadline and sends a mark to
   each of three blocked diagnostic threads. No signal interrupts the
   application waits. Added threads and counters can change the race,
   so keep this run separate from the rate measurement.

The test links counters into the view and a test entry point calling the
same library's `WebKit::NetworkProcessMain`. It counts successful GLib
message calls, sizes and ancillary records. It never reads the payload.
The verified one-time eight-byte transfer, one-byte acknowledgment and
watch handshake are reported separately from these dynamic counts.
No duplicated IPC descriptor outlives the ordinary handoff. The socket
pair's recorded inode numbers identify the two ends even across exec.

The `PROBE` record gives the actual delay, pending bytes at the supervisor
and the successful sends as a bit mask. In `HOP`, roles 0, 1 and 2 are
view, helper and NET. Marks 1 and 2 bracket the last part of the wait.
Trailing zero fields are padding.

| Kind | Fields |
| --- | --- |
| 0 | Inode of the transferred endpoint, zero in the view |
| 1 | FD, inode, peer inode at creation, purpose (1 data, 3 lifetime, 4 watch), FIONREAD, poll readiness |
| 2 | FD, sent count, last bytes, ancillary count, received count, last bytes, ancillary count |
| 3 | Thread, syscall, wait channel index in `net-hop.c`, count of poll entries |
| 4 | Thread, polled FD, requested events |
| 5 | End of snapshot for this role |

The healthy control joined the view's FD 8 to NET's FD 3. On the first
tab at +101 ms, the view had sent ten packets, last size 212 bytes. NET
received all ten and sent five, last size 31 bytes. The view received
all five including one control message. Both sides reported zero
unread bytes. The watch and lifetime sockets were empty too.

### Case 4. All queues empty

The timed series stopped after 11 desktop starts, at the first loss
(tab 1 of start 11). Both probes completed for all three roles. They
ran at +3,001 and +5,502 ms. Inode 48613 was the endpoint paired with
the view at creation, transferred once by the helper and observed as
NET's IPC socket. The same counts held at both probes.

| Endpoint | Sent packets and last size | Received packets and last size | Unread bytes |
| --- | --- | --- | ---: |
| View FD 7 | 10 × last 212 B | 1 × last 28 B | 0 |
| NET FD 3 | 1 × last 28 B | 10 × last 212 B | 0 |
| NET FD 4, lifetime | 1 × 1 B | 1 × 8 B with one descriptor | 0 |
| Helper FD 4, lifetime | 1 × 8 B with one descriptor | 1 × 1 B | 0 |
| Helper FD 3 and launcher watch | Grant and ready exchanged | Both directions checked | 0 |

No ancillary messages had crossed the WebKit link. The earlier healthy
control had one on the return path. All data, watch and lifetime
endpoints were empty with no pending read readiness. The following
private namespace thread IDs exclude the diagnostic threads. All
listed poll interests were POLLIN. The wait sets agreed at both probes.

| Thread | ARM syscall | Wait channel | FD interests |
| --- | --- | --- | --- |
| NET 2, main | 240 futex | futex_wait_queue_me | — |
| NET 4, IPC | 168 poll | poll_schedule_timeout | 3 and 6 |
| NET 5 and 11 | 240 futex | futex_wait_queue_me | — |
| NET 6, 7, 8, 9 | 168 poll | poll_schedule_timeout | 7, 8, 9, 10 respectively |
| NET 10 | 336 ppoll | poll_schedule_timeout | 11 and 12 |
| Helper 8 | 291 recv | __skb_recv_datagram | blocking receive on lifetime FD 4 |

The view logged a connection request 56 ms before the marker. The
watchdog fired at +6,006 ms, followed by helper EOF. NET was still alive
at +6,513 ms. The retry worked. CPU ticks and leader switches stayed
unchanged for 5,975 ms before the watchdog. A futex can be a condition
wait or an initialization gate. Its presence alone identifies no owner.

In the pinned code, `NetworkProcessProxy.cpp` 329–372 asks NET for
`CreateNetworkConnectionToWebProcess`. It expects a connection handle
and cookie policy. `NetworkProcess.cpp` 403–434 logs entry before making
the pair and logs the reply around its completion handler. None of these
events appeared. `Platform/IPC/glib/ConnectionGLib.cpp` 248–282 and
300–374 receives and decodes the packet before `Connection.cpp` dispatches
it. The balanced packet counts rule out a persistent socket backlog.
They cannot identify packet ten or prove which messages reached dispatch.

## Possible earlier recovery, design only

Time the first WEB connection request from the later of request and
NET initialization. Clear the timer on confirmed handoff. A production
implementation needs stable lifecycle notifications from WPE. Parsing
diagnostic text or using the earlier launcher grant as the start would
make the decision unreliable. At two seconds, recheck completion and
the tab generation. If still pending, have the launcher return 82,
close and reap the entire attempt and release its group. Let the existing
broker repeat only its original, unpainted address once. A painted page,
form submission or second failure always needs a user action. Test the
deadline, a handoff crossing the deadline, cancellation and two losses
in succession before enabling this. Saving roughly four seconds on a
loss would still leave the duration of the retry and desktop startup to
measure. Three seconds end to end is unproven.
