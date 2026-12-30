#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run only on a disposable, already initialized desktop guest with relay-tools.
set -euo pipefail
s=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -e ready && ! -e stop && ! -e hold ]]
[[ $# == 1 && ( $1 == --timing || $1 == --checks || $1 == --browser ) ]]
work=$(mktemp -d "$PWD/dns.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
if [[ $1 == --browser ]]; then
    bash "$s/build-links.sh" --dns
    bin=$TMPDIR/links-target/armv7-alpine-linux-musleabihf/release/examples/browse
else
    bash "$s/bridgebuild.sh" --locked --example dns_guest
    bin=$CARGO_TARGET_DIR/armv7-alpine-linux-musleabihf/release/examples/dns_guest
fi
install -m755 "$bin" "$work/dns-guest"
# The worker drops credentials *before* exec. Put just the loader and
# its two runtime dependencies beside this guest-only binary so the UID
# never needs directory access to the desktop image or private /data.
install -m755 desktop-extra/root/lib/ld-musl-armhf.so.1 "$work/"
ln -s ld-musl-armhf.so.1 "$work/libc.musl-armv7.so.1"
install -m644 desktop-extra/root/usr/lib/libgcc_s.so.1 "$work/"
[[ ! -e stop && ! -e hold ]]
slot=$(bash "$s/ask.sh" '/data/busybox mktemp -d /tmp/dns.XXXXXX' </dev/null)
[[ $slot =~ ^/tmp/dns\.[A-Za-z0-9]{6}$ ]]
patchelf --set-interpreter "$slot/ld-musl-armhf.so.1" --set-rpath "$slot" "$work/dns-guest"
[[ ! -e stop && ! -e hold ]]
tar -C "$work" --owner=0 --group=0 -cf - dns-guest ld-musl-armhf.so.1 libc.musl-armv7.so.1 libgcc_s.so.1 |
    bash "$s/ask.sh" "/data/busybox tar -xf - -C $slot && /data/busybox chmod 711 $slot"
[[ ! -e stop && ! -e hold ]]
job=$slot/dns-guest
if [[ $1 == --timing ]]; then job+=" --timing"; fi
if [[ $1 == --browser ]]; then
    job+=" /data/browser-root /data/desktop --https; rc=\$?; /data/busybox cat /data/desktop/home/Home/browser-check; exit \$rc"
fi
bash "$s/ask.sh" "trap '/data/busybox rm -rf $slot' EXIT; $job" </dev/null 2>&1 | tee "$work/visit"
if [[ $1 == --browser ]]; then
    grep -qx 'DNS loaded=40 failed=0' "$work/visit"
    grep -qx 'dns guard complete' "$work/visit"
    grep -q '^dns tab at close .*peak_bytes:' "$work/visit"
fi
