#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Stage only disposable browser-links.py fixtures. Both TLS servers send
# complete staged responses from the same private document tree.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "$TMPDIR"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . && $(stat -c %a .) == 700 ]]
stage=$(mktemp -d "$PWD/tls-links.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

ca=https-links
hosts=(trail.test lake.test)
pages=()
if [[ ${1:-} == --many || ${1:-} == --many-old ]]; then
    ca=https-many
    hosts+=(r{0..9}.test)
    pages=("$1")
elif [[ ${1:-} == --keep || ${1:-} == --keep-old ]]; then
    ca=https-keep
    hosts+=({k,n}{0..9}.test)
    pages=("$1")
elif [[ ${1:-} == --dns ]]; then
    ca=https-dns
    hosts=(trail.test many{0..39}.test)
    pages=("$1")
fi
if [[ ! -e $ca ]]; then
    printf -v san ',DNS:%s' "${hosts[@]}"
    sed -e "s/https-lab/$ca/g" \
        -e "s/IP:127.0.0.1,DNS:localhost/IP:127.0.0.1$san/" \
        "$here/https-stage.sh" >"$stage/ca.sh"
    cp "$here/https-loop.sh" "$stage/"
    bash "$stage/ca.sh"
fi
[[ -d $ca && ! -L $ca ]]
for host in "${hosts[@]}"; do
    openssl verify -no-CApath -no-CAstore -CAfile "$ca/ca.pem" -purpose sslserver \
        -verify_hostname "$host" "$ca/leaf.pem"
done

d=$stage/root/tls
web=$stage/root/browser-root/lumo-extras
install -d -m755 "$d"/{dev,lib,usr/bin,usr/lib,www/plain} "$web"/{web/foreground,web-apps/secure/assets}
install -m755 tls-extra/usr/bin/openssl "$d/usr/bin/"
if [[ $ca == https-keep || $ca == https-dns ]]; then
    bash "$here/keep-build.sh"
    install -m755 keep-server "$d/usr/bin/keep-server"
    install -m755 desktop-extra/root/usr/lib/libgcc_s.so.1 "$d/usr/lib/libgcc_s.so.1"
fi
cp -a desktop-extra/root/lib/{ld-musl-armhf.so.1,libc.musl-armv7.so.1} "$d/lib/"
cp desktop-extra/root/usr/lib/{libcrypto,libssl}.so.3 "$d/usr/lib/"
install -m600 "$ca/leaf.key" "$d/"
install -m644 "$ca/leaf.pem" "$d/"
install -m644 "$ca/ca.pem" "$web/web/foreground/ca-bundle.crt"
if [[ ${1:-} == --deny ]]; then
    # Use the lab's other throwaway CA. Never change either system clock.
    [[ -s https-lab/ca.pem ]] && ! cmp -s https-lab/ca.pem https-links/ca.pem || exit 1
    install -m644 https-lab/ca.pem "$web/web/foreground/ca-bundle.crt"
fi
printf 'Synthetic HTTPS control\n' >"$web/web-apps/secure/assets/index.html"
chmod 644 "$web/web-apps/secure/assets/index.html"
python3 -B "$here/browser-links.py" --pages "$d/www/plain" "${pages[@]}"
tar --owner=0 --group=0 -czf - -C "$stage/root" . | bash "$here/ask.sh" \
    '/data/busybox tar -xzf - -C /data && /data/busybox chown 7351:7351 /data/tls/leaf.key'
