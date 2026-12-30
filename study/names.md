# Name service for the desktop · proposal only

**Use the image's libc for DNS packets.** Alpine armv7 ships musl
1.2.6-r7. Its `netdb.h` returns an address list from `getaddrinfo`.
The list cannot show the original record counts, truncation flag or
both families' response codes. That API alone cannot prove completeness.
I verified that the installed ARM library exports `res_mkquery`,
`ns_initparse`, `ns_parserr` and `dn_expand`. No new dependency is needed.
This is an interface check. No live query was made.

**Boundary.** The guard starts a disposable child per lookup with a
private reply channel and dedicated UID, proposed 26202 after checking
availability. Enforce both firewall families. Allow only UDP and TCP
port 53 to one numeric resolver pinned by the guard. A configured router
can answer DNS without granting pages home access. Reject loopback and
TV addresses. Without filters or a safe resolver, fail closed.

**Completeness.** Ask A and AAAA concurrently for one absolute ASCII
name. No search list, alternate server or cache. Check sender, ID,
question, class and full record counts. Retry truncation over TCP.
Follow at most eight consistent aliases. Allow a valid no-data response
for one family. Any error, incomplete answer or over 64 addresses fails
the whole request. Validate the combined scope before filtering routes.

**Lifetime.** Keep two lookup slots per client and a three-second
deadline. On cancellation, timeout, revoke or route change kill and reap
before releasing the slot. Require parent-death termination. Prove the
limits with private fixtures for silence, truncation, mixed scope and
cancellation. Check zero traffic to a second resolver or after revoke,
with a positive control on each counter.
