# Desktop name service in the ARM study

The [guard](../bridge/src/network/dns/guard.rs) owns one pinned resolver
and two private request channels per grant. The relay gets only its
channel ends. No hostname, address or response goes into command lines
or logs. Internet consent is required. Replacing the resolver, changing
routes or ending the session revokes the grant and discards its cache.

## Where requests go

Install both owner filters before starting the guard. UID 26202 may use
UDP or TCP port 53 at one trusted numeric address. An approved router can
answer DNS independently of permission to browse home addresses. The TV
and loopback are ineligible. The guest test uses only synthetic aliases
on a private loopback with no default route.

One [child](../bridge/src/network/dns/worker.rs) handles a cache miss.
The guard opens a packet socket and starts the same binary with
`--desktop-lookup`. Before exec it drops groups and privileges, sets
no-new-privileges and requests termination on parent death. The child
checks the parent and credentials, closes extra descriptors, opens
`/dev/urandom` and installs an ARM syscall allowlist before reading the
request. It has no file-opening calls after this point. The guard gets
only a bounded list of binary addresses, completion status and TTL.
The relay checks destinations again at connect time.

## What counts as an answer

Alpine armv7 musl 1.2.6-r7 exports `res_mkquery`, `ns_initparse`,
`ns_parserr` and `dn_expand`. Its `getaddrinfo` result omits packet
counts, truncation and per-family status. The [packet reader](../bridge/src/network/dns/packet.rs)
checks label boundaries before converting names to text, so an embedded
dot cannot change the name. This revises the original plan to use libc
packet expansion. It adds no crate.

Ask for A or AAAA only where the route snapshot has a default for that
family. Start both concurrently when applicable. Use an absolute name,
no search suffix, a fresh random ID and a new socket bound to a random
dynamic port per question. Ignore mismatched replies. Retry truncation
over TCP at the same resolver. Follow up to eight consistent aliases and
require all record counts and boundaries to match. Reject malformed
records, mixed scopes and totals over 64 addresses.

Each unanswered UDP question is sent again 400 and 1200 ms after its
first successful send. Reuse the socket, ID and bytes. A readable reply
takes priority if its timer is also due. Stop on a matching response,
including refusal or truncation. TCP has no application retries. A new
alias question starts its own schedule within the original deadline.

A complete family gives its sibling at most 500 ms within the original
three-second deadline. A refusal or silence leaves the other family's
good answer usable for that connection. Only complete, positive,
policy-checked results enter the cache. The shortest contributing TTL
including aliases is clamped to 5–60 seconds. The cache holds 128 names.
Simultaneous requests for the same name share a lookup. Closing one
client releases its interest. The last cancellation kills and reaps the
child. A late answer carries its old request ID.

## Reproduction

Use a disposable desktop guest staged with the signed Alpine runtime
and `relay-tools`. Run `bash "$S/dns-guest.sh" --timing` first. Each
measurement starts at relay submission and includes the guard, process
creation, sandbox setup, local DNS replies, validation and reap. The
second lookup of each name times a cache hit. The decision threshold for
keeping a child ready is 30 ms. This omits physical network delay.

Run `bash "$S/dns-guest.sh" --checks` for policy, owner controls,
truncation, family fallback, mismatched ID, revocation, client
cancellation and 40 simultaneous names through the relay. These fixtures
do not authorize any public website or enable Internet in Start.

## ARM guest results

Keep children on demand. Across 20 distinct dual-stack names, the
median was 5.84 ms, p95 was 6.54 ms and the first lookup took 15.57 ms.
The same names from cache took 0.16 ms at the median. The guest runs
on the host computer's CPU. An 800 MHz Cortex-A9 could take several
times longer. **Child start to answer is to be measured on the TV, limit 30 ms.**

In two runs the relay handled 40 simultaneous names in 344 and 228 ms.
With no IPv6 default it sent no AAAA queries. With both defaults it
returned the working family in 508–529 ms for a silent AAAA, 511–512 ms
for a silent A and 7–11 ms for a refused AAAA. Those times include
startup. When both were silent the final check timed out in 2.912 s
and the next lookup succeeded. The wrong-ID reply before the correct
one was ignored. Both truncated replies completed over TCP. The
alternate resolver received zero queries.

The guest connected to a home address only with home access enabled.
It refused the TV in both modes. When the resolver switched from a
public address to a home address before connect, the first connection
reached the original public listener with exactly one lookup. Fresh
grants saw the changed answer and enforced the new permission.
Cancelling one waiter preserved the other. Cancelling the last freed
the slot. Revocation during a silent lookup returned and reaped the
child in 2–6 ms. No children remained after the checks.

In the guest loss replay one dropped question recovered in 407 ms and
two in 1208 ms. The resolver verified identical bytes and source port
for all retries. Dropping every datagram produced three sends per
family and an error in 2907 ms. A duplicate A reply and a lost AAAA
question still yielded both addresses in 408 ms. Losing the first two
questions on each of two alias hops took 2413 ms. A delayed TCP answer
had exactly one request on the stream.

## Browser replay

After `browser-init.sh`, run `bash "$S/dns-guest.sh" --browser` with
the private WPE and TLS inputs. This uses a test certificate, simulated
Internet permission and only local addresses inside the guest. The
page records successful and failed image loads in its pixels. The Qt
window reads those counts from the rendered frame. The resolver and
guard counters provide a separate count of names and child lifetimes.

One HTTPS visit loaded **40 of 40 images on 40 different names** with
zero errors. The document used a 41st name. All 41 queries went to the
pinned resolver. The guard started and reaped 41 children, with two
at once at the peak. The largest individual child reached 472 KiB RSS
as measured by `wait4`. From navigation start to page finish took
12.05 s in the guest with HTTP/1.1 keep-alive and 32 relay slots.

The tab's memory group peaked at 42.1 MiB. At close it held 42.0 MiB
including 28.3 MiB of anonymous and shared memory. The browser group
held 130.6 MiB and the enclosing session 266.5 MiB, including file
cache. The latter two are closing samples. These groups are nested,
so their numbers must not be added.
