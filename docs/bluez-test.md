# One temporary LE fixture

Run `python3 -B tools/bluez_test.py mouse --dry-run` for five seconds of
nonconnectable advertising. For one live visit, the TV session runs
`python3 -B tools/bluez_test.py mouse --seconds 90`, substituting a role below.
Use the TV's pairing screen in the lab. Keep the test focused on a safe
input target. The keyboard types only four letters. The remote has a volume
key, so skip that role during quiet hours. Nothing samples a physical input.
This one-off test uses the system Python, dbus-python and PyGObject.

One role per visit. BlueZ controls the adapter identity. Start with no
connections or other advertising. Pair only the test TV during the visit.
The worker registers a temporary default agent on a separate connection.
Only a single newly connected peer is eligible. KeyboardOnly reads the
TV's six digits from the operator's interactive terminal with echo off.
Other roles use NoInputNoOutput. The program rejects PIN and confirmation
requests, unrelated services and requests from existing devices. Nobody
needs to change power, discovery, trust or pairing settings. An existing device object
vetoes the test connection. Ctrl-C ends a visit early. The worker owns a
private D-Bus connection and the advertisement has a BlueZ timeout. A
separate supervisor bounds even a stalled worker to 300 seconds.

The only removal eligible is a newly created, untrusted, bonded peer which
accessed this fixture through a protected GATT operation. A subscription
alone has no peer identity. A separate parent checks the original adapter,
paired records and complete device set again after unregistering. A changed
or ambiguous identity, a new trusted device, loss of both processes or a
BlueZ restart can leave a pairing behind. No cleanup runs against a guessed
device. A refused or incomplete pairing can leave an unpaired cache entry.
The program prints elapsed times, counts and errors only. It counts D-Bus
notifications submitted. Compare actual arrivals at the receiver.

Use `--early-drops 3` to keep the same advertisement through up to three
disconnects before pairing. The accepted range is 0 to 3, default 0.
Only the same BlueZ device path may return. The original deadline remains
in force and pairing ends the allowance.

For the timed mouse, `--name-bytes 14` changes only the local name to
14 ASCII bytes. The default 16 preserves the usual role names. The
`trace ad` line counts requested advertising structures with their two
header bytes. BlueZ chooses flags, placement and any shortening. D-Bus
does not confirm the final name location or scan response size.

Lines starting with `trace ` use UTC milliseconds for observed events.
Pairing starts at the agent's first authorization or passkey request.
Encryption is first confirmed by a protected GATT operation. These
are application observations. A link with no agent callback or protected
access has no corresponding timestamp. A disconnect time uses the first
notice, allowing up to 200 ms for BlueZ's reason. None of these lines
authorizes a peer or changes which pairing the supervisor can remove.

On exit the worker unregisters its own agent. [BlueZ 5.88's agent
manager](https://github.com/bluez/bluez/blob/5.88/src/agent.c#L147-L163)
returns to the next registered default. The public
[agent API](https://bluez.readthedocs.io/en/latest/agent-api/) has no
default-agent query. The tool checks that KDE's daemon has the same bus
owner after the visit. This cannot prove that it answers a new pairing.

Each temporary advertisement requests a 30 ms interval using the two
uint32 millisecond properties in [BlueZ 5.88](https://github.com/bluez/bluez/blob/5.88/src/advertising.c#L1045-L1050).
The adapter configuration stays untouched. Registration does not measure
the air interval. Allow 15 seconds per scan count if the request has no
observable effect.

## Measuring reconnection

The TV session runs `python3 -B tools/bluez_test.py sleep --seconds 240`.
Pair once. Keep the pointer near the centre. The first 20 movements
go ten pixels right and ten left. After a second to drain the reports the
fixture asks BlueZ to disconnect only the sole newly claimed peer. It
waits for observed link loss, stays off air for 5, 5 and 45 seconds in turn
and reuses the same advertisement, GATT service and bond each time.
Each return needs the same path and identity, Paired and Bonded still
true and a fresh StartNotify for the mouse. A cached subscription flag
alone never counts. Expect 80 submissions in an uninterrupted test.

A TV-initiated drop while connected adds a five-second round. For standby
press Power when the tool prints `standby window open` after round three.
It holds the link quietly for up to 30 seconds. Wake the TV during the
five-second silence after its drop. Expect 100 submissions in all. The
limit is six rounds in total. No registration extends the visit. A new
pairing request, lost bond, changed existing device or foreign connection
stops the run. An incomplete burst is marked interrupted.

Each round logs the requested silence and three monotonic times in ms
from BlueZ accepting the new advertisement to the observed connection,
subscription and first submission. A dash means the event was absent.
No first submission in 20 seconds ends the visit with `return-timeout`.
Compare these times with the receiver's first report and its own interval
from Power to listening. A D-Bus callback can lag the radio event.

## Measuring motion

For a constant rate use `python3 -B tools/bluez_test.py steady60 --seconds 120`.
Expect 3,600 reports in 60 seconds with the same 50-right, 50-left motion.
Each second gives UTC milliseconds since the Unix epoch, the running
total, the longest gap so far and that second's longest gap. Both gaps
use the monotonic time just after a successful send. `interval` is the
raw Device1 ConnectionInterval value if available. [BlueZ 5.88](https://raw.githubusercontent.com/bluez/bluez/5.88/doc/org.bluez.Device.rst)
does not list this property, so expect `unknown`. The 30 ms advertising
interval does not measure the connected link.

Run `python3 -B tools/bluez_test.py steady --seconds 120`. Start the pointer near
the centre. Allow 60 seconds after subscription. Every block has 50 one-pixel
steps right followed by 50 left. Look for a 50-pixel excursion and return.
Picture batching can merge steps at the turn, so use a total of raw reports
as an independent count when available. No button or wheel activity.
The 16 constant padding bits carry a little-endian index that ordinary
HID parsing discards. No receiver depends on that index.

The first 30 seconds target 18 blocks at 60 reports/s. The next 30 target
37 whole blocks at 125 reports/s, leaving 0.4 s at rest. Expect 5,500 reports
and zero net movement on completion. Each line gives the block time and
lateness at its end. An early exit or missed deadline reports the actual
total and one reason token, for example `state-stale`, `unsubscribed`,
`link-gone`, `foreign`, `suspended` or `dbus-slow`. The state check is
asynchronous. Only one reply may be outstanding. The last valid sample
expires two seconds after its request. A foreign connection signal ends
the test immediately.

The one-second lines show `submitted_hz` for notifications sent into D-Bus.
`through` is the submission count before the most recent state request
answered by BlueZ on that connection. `bluez_fence_hz` is its change per
second. A delayed reply can move counts between adjacent seconds.
PropertiesChanged has no per-notification acknowledgement. Only a count
at the receiver can establish Bluetooth delivery. D-Bus timing alone
cannot establish link or display latency.

## Receiver checks

Count reports separately from actions. One down and its release count as
two reports. Battery starts at 80% unless noted. The expected values below
are predictions for a live visit. Only the registration test ran here.

| Role | What to check |
|---|---|
| mouse | One mouse, keyboard collection idle. Six ID 1 reports. Move +12, −7, wheel −1, one left click. No letters. |
| plain-mouse | Same six reports. One three-button mouse without the second collection. |
| steady | 55 complete blocks, 5,500 input values, no clicks, zero net steps. |
| steady60 | 36 complete blocks, 3,600 input values at 60 Hz over 60 s, no clicks, zero net steps. |
| reordered | Keyboard ID 2 before pointer ID 1 in both the map and references. Same six pointer reports. |
| controller | Two reports. Sticks (12345, 54321) and (0, 65535), triggers 127 and 1023, hat 7, buttons 1, 11, 14 and Share, then neutral. |
| alternate | Same two semantic states with the alternate Series controller field order. |
| remote | Two consumer reports, one volume-up tap, zero keyboard events. |
| keyboard | Authenticated read required. On successful passkey pairing, eight reports type lumo on a US layout. No Enter. |
| no-code | Keyboard with no authenticated-read requirement. TV should refuse unauthenticated pairing. Zero input reports even if accepted. |
| scan-name | BlueZ chooses the local-name field placement. Check one named mouse and six reports. Verify scan response placement independently. |
| no-name | No local-name field requested. Expect one generic mouse, six reports, no address on screen. |
| long-name | One UTF-8 name, possibly shortened by BlueZ, no broken character. Six mouse reports if advertising succeeds. |
| battery | Read 100%, then 5%. One battery notification when subscribed plus six mouse reports. |
| sleep | One bond, three returns without pairing, 20 mouse reports initially and after every return. Zero net movement per complete burst. |
| vanish | Six reports then the application ends. No stuck button. The OS still owns the link and may send a normal disconnect. |
| heart-rate | Heart Rate and Battery services only. Zero input listings and zero input reports. |
| speaker | Speaker appearance and Battery only. Zero input listings and zero audio. This checks filtering, not a classic audio connection. |

## Cases for the isolated emulator

The public D-Bus API does not give this program reliable control of address
rotation, the exact name field placement, the pairing agent's negotiated
method, bond rejection or a radio loss without a disconnect. No adapter
reconfiguration or third-party bond deletion is used to simulate these.

| Case | Receiver criterion |
|---|---|
| Lost bond once | One expired bond, one prompt to remove and pair again. One new pairing succeeds. |
| Lost bond repeatedly | The same bounded failure, no reconnect loop and no automatic removal after days away. |
| Passkey missing | Zero keys accepted. |
| Truncated map | One Unsupported device result, zero keys accepted. |
| Short, long or out-of-range input | Count each skipped report, keep the link and accept the next valid report. |
| Bursty input | Compare 5,000 source events over five seconds with serviced input, queue bounds and continued Home response in the isolated guest. |

Malformed and high-rate traffic is excluded from the radio program. E5
already models the damaged map, stale bond, reconnect and loss scenarios.
The table is a checklist, not a claim that every case has run.

See the BlueZ [GATT API](https://bluez.readthedocs.io/en/latest/gatt-api/),
[advertising API](https://bluez.readthedocs.io/en/latest/advertising-api/)
and [adapter API](https://bluez.readthedocs.io/en/latest/adapter-api/).
