# Desktop network design

**First use.** Opening Browser or using SSH asks “Let the desktop use
the Internet?” Offer **Allow** and **Not Now**, with the decision
changeable in Desktop Settings. Until Allow, make no connection or DNS
query. Give Browser and Desktop separate **Allow home addresses**
switches, both off. A blocked SSH request points to that setting.
Internet stays out of Start until the controls below pass.

Keep the desktop and each tab in separate namespaces without external
routes. A supervised, unprivileged relay outside receives one private
channel per client, bound to its permissions by the supervisor. It owns
the outward sockets and forwards bytes. No connected socket passes to
the client. Revocation closes active streams, cancels DNS and clears
cached answers.

Only the tab's network worker reaches its private loopback SOCKS5
adapter. Use [WPE 2.54.6](https://deb.debian.org/debian/pool/main/w/wpewebkit/wpewebkit_2.54.6.orig.tar.xz)
`webkit_network_session_set_proxy_settings` with no exclusions. Disable
WebRTC, speculative DNS and direct connections. WebKit checks TLS against
a read-only CA bundle. If the clock is unset, show “Set the TV clock
before browsing.” Never offer a certificate override. Replacing a renderer
leaves the same network session,
tab budget and policy in place. Neither renderer, the window nor Qt
inherits a channel. A page gets no direct DNS, sockets, desktop files
or Lumo services. SSH uses a separate desktop connector. Keep UDP off
until a bounded mosh path is tested.

The relay resolves names through the TV's configured resolver only.
Check literals and every answer before connecting to a pinned numeric
address. Reject mixed answers. Repeat on each new connection, including
redirects. Always deny the TV's addresses, loopback, link-local, multicast,
broadcast and ambiguous or translated forms. Admit private and directly
connected unicast only with home permission. Reject other special ranges
using the IANA [IPv4](https://www.iana.org/assignments/iana-ipv4-special-registry/)
and [IPv6](https://www.iana.org/assignments/iana-ipv6-special-registry/)
registries. Stop on stale interface or route information.

**Second barrier.** The ARM guest running the TV's 3.10 kernel lists
`owner` and `filter` in both IPv4 and IPv6 matches and tables. Use separate
relay UIDs for Internet only and home access. Deny TV addresses to both
and home addresses to the first. Keep resolution with the trusted resolver.
Require both firewalls before enabling access. Registration alone does
not prove enforcement.

**Initial limits per tab.** Allow 12 TCP connections including up to
4 connecting, 2 pending lookups, 3 s for DNS, 10 s for connect and 60 s
without progress. Use 16 KiB per direction and pause reads when full.
Give each tab and SSH separate queues, budgets and scheduling turns.
Measure 5, 15 and 30 Mbit/s in the guest. Review the design if the bare
relay takes half a core or more at 15 Mbit/s or cannot sustain it.

**Proof in an isolated guest.** With synthetic DNS and endpoints,
require zero queries when off, a public success when on, and a home
success only for the granted client. Count zero arrivals for a TV
alias, mixed answers, rebinding, a redirect home and a direct connection.
Repeat across a site change and revoke mid-transfer. For each denial,
deliberately feed the checker a forbidden arrival and require failure.
Test both firewall identities independently. Require an unset clock and
a bad certificate to block HTTPS. Count zero speculative queries and
WebRTC traffic. Saturate one tab and time SSH and a second tab alongside it.

## Bare transfer cost in the ARM guest

The [relay_bench example](../bridge/examples/relay_bench.rs) needs the
private ARMv7 guest with the TV kernel. It creates a new network namespace,
requires no IPv4 route and uses only its own loopback. Stage the example
like `browse` in the outer guest. It takes no arguments.

| Offered Mbit/s | Direct Mbit/s | Through both copies Mbit/s | Adapter CPU ms | Relay CPU ms | Sum as % of a guest core |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 5 | 5.000 | 5.000 | 40.5 | 25.4 | 1.65 |
| 15 | 15.000 | 15.000 | 36.1 | 34.3 | 1.76 |
| 30 | 30.000 | 30.000 | 56.5 | 57.7 | 2.85 |

The sender paced 20 ms blocks for one second of warmup and four seconds
of measurement. The receiver verified every byte and the final EOF.
Two threads copied TCP to a Unix socket pair and back to TCP in chunks
of up to 16 KiB. Thread CPU clocks exclude the sender and receiver.
This measures one-way copy cost. It omits connection handling, DNS,
policy, TLS and real network I/O. The 15 Mbit/s result passes the guest
gate. Repeat on the TV before drawing conclusions about its 800 MHz
Cortex-A9.
