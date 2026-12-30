#!/bin/bash
# Reuse the isolation, checksums, cleanup and namespace of the Linux input rig.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
export E S="$E/study" QEMU_AUDIO_DRV=none SDL_AUDIODRIVER=dummy
mkdir -p tools
cp "$S"/{desktop.sh,apps.sh} .
# A private copy of the frozen E5 engines, plus the E6 model sources.
cp -a --reflink=auto "$E"/{hardware,native,sim,desktop,tools} .
[[ -d build/engines ]] || cp -a --reflink=auto "$E/../lumo-tv-emulator-e5/build" .
(cd build/engines/programs && sha256sum --check --quiet SHA256SUMS)
cp "$S/connect.py" tools/
python3 - <<'PY'
from pathlib import Path
p=Path('tools/check-sideways.sh')
s=p.read_text().replace('runner=bolt_guest.py','runner=connect.py')
s=s.replace('cp "$R/rig/session.py" snap/rig/board.py','''cp "$R/rig/session.py" snap/rig/board.py
sed -i 's/level=600, clock_divisor=/level=600, cores="tv", clock_divisor=/' snap/rig/board.py
grep -q 'cores="tv"' snap/rig/board.py
sed -i 's/status = dict(host=/status = dict(cores=data.get("cores"), host=/' snap/rig/board.py''')
s=s.replace('cp -a --reflink=auto "$K/a/tree" tree','''cp -a --reflink=auto "$K/a/tree" tree
if [[ ${EXTRA:-0} == 1 ]]; then
    cp -a --reflink=auto "$TMPDIR/desktop-extra/root" data/desktop
    mkdir -p data/desktop/metrics
    cp "$TMPDIR"/aroot/usr/local/bin/{meter,wayprobe} data/desktop/usr/local/bin/
    cp "$TMPDIR"/Sample.{png,jpg} data/desktop/
    cp -a "$TMPDIR/bench-add/." data/
elif [[ ${COMPARE:-0} == 1 ]]; then
    cp -a --reflink=auto "$TMPDIR/set-files" data/desktop
    cp -a --reflink=auto "$TMPDIR/set-ice-feh" data/control
    for folder in data/{desktop,control}; do
        mkdir -p "$folder"/{home/test,metrics,usr/local/bin,var/lib/dbus}
        cp "$TMPDIR"/aroot/etc/{passwd,group,hosts,hostname,machine-id} "$folder/etc/"
        cp "$TMPDIR/aroot/etc/machine-id" "$folder/var/lib/dbus/"
        cp "$TMPDIR"/aroot/usr/local/bin/{damage,meter,wayprobe,shmbuf.so} "$folder/usr/local/bin/"
    done
elif [[ ${WAY:-0} == 1 ]]; then
    cp -a --reflink=auto "$TMPDIR/aroot" data/desktop
    cp -a --reflink=auto "$TMPDIR/web-data/lumo-extras/web/foreground" data/desktop/wpe
    cp "$TMPDIR"/Sample.{png,jpg} data/desktop/
elif [[ ${ICE_ONLY:-0} == 1 ]]; then
    cp -a --reflink=auto "$TMPDIR/fs-ice-fox" data/desktop
    mkdir -p data/desktop/{home/test,metrics,usr/local/bin,var/lib/dbus}
    cp "$TMPDIR"/aroot/etc/{passwd,group,hosts,hostname,machine-id} data/desktop/etc/
    cp "$TMPDIR/aroot/etc/machine-id" data/desktop/var/lib/dbus/
    cp "$TMPDIR"/aroot/usr/local/bin/{damage,meter} data/desktop/usr/local/bin/
else
    cp -a --reflink=auto "$TMPDIR/aroot" data/desktop
    if [[ ${DIAGNOSE:-0} == 1 ]]; then
        cp "$TMPDIR/ice128.sqfs" data/ice.sqfs
        cp "$TMPDIR/ice-fox.sqfs" data/full.sqfs
    else
        cp -a --reflink=auto "$TMPDIR/desktopfs" data/control
        cp -a --reflink=auto "$TMPDIR/web-data/." data/
    fi
fi
cp "$TMPDIR/cage" data/cage
for root in data/{desktop,control}; do
    [[ -d $root ]] || continue
    cp "$TMPDIR/desktop.sh" "$root/start"
    cp "$TMPDIR/apps.sh" "$root/apps"
done
cp "$TMPDIR/desktopfs/bin/busybox" data/busybox
''')
s=s.replace('420 python3','3600 python3').replace('360 nsenter','3500 nsenter').replace('in {1..145}','in {1..260}')
p.write_text(s)
PY
export DIVISOR=2
exec bash tools/check-sideways.sh --bolt
