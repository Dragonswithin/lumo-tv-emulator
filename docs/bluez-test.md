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
No agent is installed or replaced. Nobody needs to change the computer's
power, discovery, trust or pairing settings. An existing device object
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

## Receiver checks

Count reports separately from actions. One down and its release count as
two reports. Battery starts at 80% unless noted. The expected values below
are predictions for a live visit. Only the registration test ran here.

| Role | What to check |
|---|---|
| mouse | One mouse, keyboard collection idle. Six ID 1 reports. Move +12, −7, wheel −1, one left click. No letters. |
| plain-mouse | Same six reports. One three-button mouse without the second collection. |
| reordered | Keyboard ID 2 before pointer ID 1 in both the map and references. Same six pointer reports. |
| controller | Two reports. Sticks (12345, 54321) and (0, 65535), triggers 127 and 1023, hat 7, buttons 1, 11, 14 and Share, then neutral. |
| alternate | Same two semantic states with the alternate Series controller field order. |
| remote | Two consumer reports, one volume-up tap, zero keyboard events. |
| keyboard | Authenticated read required. On successful authenticated pairing, eight reports type lumo on a US layout. No Enter. The existing BlueZ agent determines the pairing method. |
| no-code | Keyboard with no authenticated-read requirement. TV should refuse unauthenticated pairing. Zero input reports even if accepted. |
| scan-name | BlueZ chooses the local-name field placement. Check one named mouse and six reports. Verify scan response placement independently. |
| no-name | No local-name field requested. Expect one generic mouse, six reports, no address on screen. |
| long-name | One UTF-8 name, possibly shortened by BlueZ, no broken character. Six mouse reports if advertising succeeds. |
| battery | Read 100%, then 5%. One battery notification when subscribed plus six mouse reports. |
| sleep | Link stays up. Twenty seconds of quiet then twenty alternating one-pixel movements per cycle. Zero net movement and no button. |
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
