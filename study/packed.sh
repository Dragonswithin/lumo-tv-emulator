#!/bin/bash
set -euo pipefail
cd "$TMPDIR"
S=$E/study
[[ $PWD == /var/tmp/project-step.* && -O . ]]
image=${1:-ice-fox.sqfs}
if [[ ${DIAGNOSE:-0} == 1 ]]; then
    bash "$S/ask.sh" '/data/busybox sha256sum /data/ice.sqfs' </dev/null >icehash
else
    bash "$S/ask.sh" '/sbin/cat >/data/ice.sqfs && /data/busybox sha256sum /data/ice.sqfs' <"$image" >icehash
fi
[[ $(cut -d ' ' -f1 <icehash |head -1) == $(sha256sum "$image"|cut -d ' ' -f1) ]]
mkdir -p minimal/desktop/usr/local/bin
cp cage minimal/
cp aroot/usr/local/bin/{damage,meter} minimal/desktop/usr/local/bin/
cp "$S/desktop.sh" minimal/desktop/usr/local/bin/start
cp "$S/apps.sh" minimal/desktop/usr/local/bin/apps
tar --owner=0 --group=0 -C minimal -czf minimal.tgz .
bash "$S/ask.sh" '/data/busybox tar xzf - -C /data && /data/busybox cp /data/desktop/etc/machine-id /data/desktop/var/lib/dbus/machine-id2 && /data/busybox mv /data/desktop/var/lib/dbus/machine-id2 /data/desktop/var/lib/dbus/machine-id' <minimal.tgz
cp one/bench/status packed.before
bash "$S/ask.sh" 'PACKED=1 /data/cage 610 /usr/local/bin/start ice 1280 720 fast' </dev/null
cp one/bench/status packed.after
