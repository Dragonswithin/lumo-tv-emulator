#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Stage only the disposable browser-links.py fixtures. The scratch launcher
# supplies /etc/hosts and the scratch TLS server uses openssl s_server -HTTP.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "$TMPDIR"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . && $(stat -c %a .) == 700 ]]
stage=$(mktemp -d "$PWD/tls-links.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if [[ ! -e https-links ]]; then
    sed -e 's/https-lab/https-links/g' \
        -e 's/IP:127.0.0.1,DNS:localhost/IP:127.0.0.1,DNS:trail.test,DNS:lake.test/' \
        "$here/https-stage.sh" >"$stage/ca.sh"
    cp "$here/https-loop.sh" "$stage/"
    bash "$stage/ca.sh"
fi
[[ -d https-links && ! -L https-links ]]
for host in trail.test lake.test; do
    openssl verify -no-CApath -no-CAstore -CAfile https-links/ca.pem -purpose sslserver \
        -verify_hostname "$host" https-links/leaf.pem
done

d=$stage/root/tls
web=$stage/root/browser-root/lumo-extras
install -d -m755 "$d"/{dev,lib,usr/bin,usr/lib,www/plain} "$web"/{web/foreground,web-apps/secure/assets}
install -m755 tls-extra/usr/bin/openssl "$d/usr/bin/"
cp -a desktop-extra/root/lib/{ld-musl-armhf.so.1,libc.musl-armv7.so.1} "$d/lib/"
cp desktop-extra/root/usr/lib/{libcrypto,libssl}.so.3 "$d/usr/lib/"
install -m600 https-links/leaf.key "$d/"
install -m644 https-links/leaf.pem "$d/"
install -m644 https-links/ca.pem "$web/web/foreground/ca-bundle.crt"
printf 'Synthetic HTTPS control\n' >"$web/web-apps/secure/assets/index.html"
chmod 644 "$web/web-apps/secure/assets/index.html"
python3 -B "$here/browser-links.py" --pages "$d/www/plain"
tar --owner=0 --group=0 -czf - -C "$stage/root" . | bash "$here/ask.sh" \
    '/data/busybox tar -xzf - -C /data && /data/busybox chown 7351:7351 /data/tls/leaf.key'
