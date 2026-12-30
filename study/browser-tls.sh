#!/bin/bash
# Synthetic WPE run only. Use https-stage.sh first in the same project_step.
# This temporary CA replaces the guest's CA bundle only in the disposable
# browser root, which has no route off loopback. No certificate is installed.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
stage=$(mktemp -d "$PWD/tls-browser.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
d=$stage/tls
web=$stage/browser-root/lumo-extras
install -d -m755 "$d"/{dev,lib,usr/bin,usr/lib,www/plain} "$web"/{web/foreground,web-apps/secure/assets}
install -m755 tls-extra/usr/bin/openssl "$d/usr/bin/"
cp -a desktop-extra/root/lib/{ld-musl-armhf.so.1,libc.musl-armv7.so.1} "$d/lib/"
cp desktop-extra/root/usr/lib/{libcrypto,libssl}.so.3 "$d/usr/lib/"
install -m600 https-lab/leaf.key "$d/"
install -m644 https-lab/leaf.pem "$d/"
install -m644 https-lab/ca.pem "$web/web/foreground/ca-bundle.crt"
printf 'Synthetic HTTPS control\n' >"$web/web-apps/secure/assets/index.html"
chmod 644 "$web/web-apps/secure/assets/index.html"
cat >"$d/www/plain/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><title>Trail map</title>
<style>
body { margin:0; color:#16314b; background:#f2f5fb; font:24px/1.55 sans-serif }
header { height:90px; background:#007960; color:white; font-size:34px; line-height:90px }
main { padding:8px 80px }
i { display:inline-block; margin-left:20px; width:40px; height:40px }
</style>
<header><i></i><i style="margin-left:40px"></i> &nbsp;Weekend in the hills</header>
<main><h1>Saturday morning</h1><p>Meet at the lake at 08:30.</p>
<p id="state">Reading a local page over HTTPS…</p></main>
<script>
const seen = document.cookie.split('; ').includes('sample=seen');
document.cookie = 'sample=seen; Secure; Path=/; SameSite=Strict; Max-Age=600';
if (location.protocol === 'https:' && isSecureContext && document.cookie.includes('sample=seen')) {
  document.querySelector('i').style.background = '#43d584';
  if (seen) document.querySelectorAll('i')[1].style.background = '#7544ac';
  document.querySelector('#state').textContent = seen ?
    'The browser remembered the sample preference.' : 'A sample preference has been saved.';
}
</script>
HTML
chmod 644 "$d/www/plain/index.html"
tar --owner=0 --group=0 -czf - -C "$stage" . | bash "$E/study/ask.sh" \
    '/data/busybox tar -xzf - -C /data && /data/busybox chown 7351:7351 /data/tls/leaf.key'
bash "$E/study/ask.sh" '/data/browse /data/browser-root /data/desktop --https' </dev/null
