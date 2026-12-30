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

## The two locks

The next series used `--net-stack-control` to check collection, then
`--net-stacks` until the next loss. Both deliberately keep the original
initialization order. Only the offline NET test entry reads its own
threads. At the first mark, record each thread's syscall and the current
SP and PC. Check that SP lies in a writable anonymous stack mapping,
read at most 16 KiB above SP, then check the syscall and SP again. Retain
up to 48 candidate executable addresses and their module coordinates.
Discard the rest. No raw stack leaves NET. Kinds 6, 7 and 8 carry thread
state, candidate PCs and the count or error. `net-stacks.py` on stdin
uses matching local GNU build IDs. Stack scanning can find stale values.
Use the source and call instructions to check the candidate chain.

The tenth fresh desktop stalled on its second tab. The two marks were
+3,001 and +5,503 ms. Collection inside NET began at +3,005 ms. Main
and the GIO worker were sampled at +3,020 and +3,176 ms. All nine
application threads had complete samples. The view watchdog fired at
+6,004 ms. NET was still alive at +6,514 ms. The normal retry succeeded.

| NET thread | State and resolved calls, outermost first |
| --- | --- |
| 2, main | AddWebsiteDataStore → NetworkSessionSoup → SoupNetworkSession → soup_session_new_with_options → type_class_init_Wm → local-address property → g_inet_socket_address_get_type → g_once_init_enter → private futex wait A |
| 11, GIO | g_task_thread_pool_thread → async_init_thread → GDBus connection init → g_dbus_address_connect → g_socket_client_connect → g_proxy_address_get_type → g_inet_socket_address_get_type_once → g_type_add_interface_static → pthread_mutex_lock → private futex wait B |
| 5 | GLib pool spawner waiting in g_async_queue_pop_intern_unlocked on a third futex |
| 4, 6–9, 10 | IPC and event loops still polling, including FD 3 on thread 4 |

A and B differed. Both waits had operation 128. Matched Debian debug
files resolved WPE, GLib, GIO and GObject. The libsoup debug file for
the exact build was unavailable. The ARM instruction at libsoup offset
`0x4fce2` calls `g_inet_socket_address_get_type` immediately before
`g_param_spec_object`. The pinned libsoup 3.8.2 `soup-session.c`
2701–2706 identifies `local-address`. The GIO getter calls the once gate
at `0x63de2` and its initializer at `0x63dea`.

In GLib 2.90.3, `gobject/gtype.c` 2749–2764 holds
`class_init_rec_mutex` across class initialization. Lines 2228–2233
release the type write lock around the callback. The recursive mutex
remains held by thread 2. Thread 11 entered the address type's once
section first. Adding its interface at `ginetsocketaddress.c` 57 calls
`g_type_add_interface_static`, which needs the same recursive mutex at
`gtype.c` 2654. Main waits for thread 11 to finish registration in
`glib/gthread.c` 692–700. This completes the cycle. The once condition
releases its own mutex while waiting.

### Startup ordering in WPE 2.54.6

The receiver is already listening at initialization. The allocator
selection in `NetworkProcess.cpp` 319–329 and resolver setup in
`NetworkProcessSoup.cpp` 126–134 precede the marker. The UI sends
`AddWebsiteDataStore` before the first WEB connection request.
`NetworkProcess.cpp` 713–744 and `NetworkSession.cpp` 91–97 construct
the session. The base session schedules storage, cache and tracker work.
SQLite initialization for the tracker can overlap construction of
the cookie jar. Neither blocked stack contains SQLite, TLS module
loading or a proxy lookup. The first Soup session at
`WebCore/platform/network/soup/SoupNetworkSession.cpp` 99–149 overlaps
GIO's asynchronous bus setup. Even a local bus connection tests
`G_IS_PROXY_ADDRESS` in `gio/gsocketclient.c` 1187.

### Controlled reproduction and cost

Run `bash "$S/net-order.sh"` with the same disposable ARM guest.
Each trial runs a fresh unprivileged process with the verified engine
libraries, private network namespace and a five-second alarm. A test
thread requests GProxyAddress. In the original order, hold it at the
GInetSocketAddress interface call until SoupSession asks for its
local-address property. Release the test barrier **before** observing
either wait. Verify both live kernel wait channels, private wait arguments
and different stable addresses at 100 and 300 ms. On this kernel the
standalone helper can report syscall number zero. The test uses the
kernel wait channels for classification. The sandbox capture above
reported syscall 240 directly.

| ARM class test | Blocked | Completed |
| --- | ---: | ---: |
| Original order | 20/20 | 0/20 |
| Both classes initialized first | 0/20 | 20/20 |

`net-main.c` takes process-lifetime references to GInetSocketAddress
and SoupSession before calling WebKit. The latter registers its proxy
resolver, TLS database, socket connectable, local address and TLS
interaction property types together. No session instance is created.
The matching test executable counted one thread on entry and one
immediately after initialization in all 20 controls. No WebKit or GDBus
worker was started by the test until then. This measures threads alive at
those points and cannot detect a thread created and joined in a constructor.

Median cost was **0.804 ms** (0.739–1.486 ms), **8 KiB private dirty**
and **172 KiB resident** per fresh process. Both memory deltas came
from `smaps`. Resident memory includes shared library pages. This is
the up-front cost of work normally done later in the same process.
It does not measure a permanent 172 KiB increase or physical TV time.

The regular browser and `--net-observe` use the new entry. Only the
explicit hop and stack diagnostics retain the original order for
reproduction. The single unpainted-address retry remains unchanged.

Repeat the two-tab sequence with fresh processes using
`bash "$S/net-observe.sh" 1 75 >replay`. Require all 150 initial
handoffs with `python3 -B "$S/net-results.py" --clean 75 <replay`.
An interrupted series can be resumed with the next start number.

**Cross-check.** All 75 two-tab desktop starts passed. There were 150
fresh NET processes, 150 handoffs, zero watchdogs and zero retries. The
same strict check rejected the original 30-start trace with one retry.
After start 18 a comment edit to the running host script interrupted
its final exit after it had reported success. The recorded guest checks
and handoffs for starts 1–18 passed independently. The series resumed
at 19. A TV visit pause separated starts 22 and 23 into two guests.

| Interval, guest ms | Min | Median | p95 | Max |
| --- | ---: | ---: | ---: | ---: |
| NET marker to handoff | 9 | 20 | 48 | 294 |
| Later of marker and view request to handoff | 4 | 18 | 42 | 81 |

The two longest marker intervals were the first launch in each guest.
The 294 ms interval included 255 ms until the view requested the
connection. Each process ran once. The class test supplies the causal
evidence. The ordinary run alone cannot exclude another rare failure.

## Other processes

| First use | Overlap and decision |
| --- | --- |
| WEB power profile monitor, GDBus, GSocketClient | `WebPage.cpp` 954 → `Page.cpp` 448 → `LowPowerModeNotifierGLib.cpp` 32 can start the same asynchronous GIO side. WEB does not create the first SoupSession here. Leave unchanged. |
| GDBusProxy, GDBusConnection, GTask | `gdbusconnection.c` 8035 and 8198–8210 create the connection and task before asynchronous initialization. This worker cannot be their first registrar. |
| WEB and view GSocket, GCancellable | Created before IPC dispatch in `ConnectionGLib.cpp` 97–108 and 351–374. `gsocket.c` 285–292 already initializes GSocketAddress. |
| GUnixFDMessage, GUnixFDList | IPC can use these concurrently. GUnixFDList has no interface attachment at `gunixfdlist.c` 58. No matching class-lock wait was found. |
| View inspector, bus and time zone | Inspector setup requires absent environment variables. The bus query in `WebProcessPoolGLib.cpp` 346 is synchronous. The date cache may start a timedate proxy, but its first-use timing remains unverified. No matching SoupSession initialization in the view. |

### Upstream and TV handoff

GLib 2.90.3 still takes the recursive lock during interface registration.
[GLib 2.91.0 NEWS](https://github.com/GNOME/glib/blob/2.91.0/NEWS#L108)
records change !5378. [The updated registration code](https://github.com/GNOME/glib/blob/2.91.0/gobject/gtype.c#L2508-L2525)
uses the type write lock alone. [2.91.1](https://github.com/GNOME/glib/blob/2.91.1/gobject/gtype.c#L2508-L2525)
retains this change. It breaks this specific cycle. No upgrade or test of
a newer library was performed.

The TV build pins the same GLib and uses the same start order. No
failure on the TV has been traced to this cause.

For the TV session, apply [net-wpe.patch](net-wpe.patch) with
`patch --batch --fuzz=0 -p1` inside the prepared `webkit` tree after
`web/gpu/tests/wpe-build/prepare.py` and before configuring. It moves
the same two calls into the first lines of the library's NET entry.
The patch applied in a dry run against the pinned source. The TV build,
platform hash review and receipt update remain with the TV session.
