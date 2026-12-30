#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run through project_step.py. All changes belong to a fresh, closed M60 guest.
set -euo pipefail
umask 077
ulimit -c 0
[[ $# -ge 1 ]] || { echo "Usage: $0 RELEASE_FOLDER [CLIP ...]" >&2; exit 2; }
[[ ${TMPDIR:-} == /var/tmp/project-step.* && -O $TMPDIR && ! -L $TMPDIR && $(stat -c %a "$TMPDIR") == 700 ]]
export E=$(realpath "$(dirname "$0")/..")
if [[ $1 == --bolt ]]; then
    runner=bolt_guest.py
    [[ $# == 1 ]]
else
    runner=sideways_guest.py
    release=$(realpath -e "$1")
fi
shift
export S=${LUMO_GUEST_RIG:-$HOME/.local/share/lumo-tv/handover-2026-12-28/scratch}
export R=${LUMO_GUEST_ROOT:-/var/tmp/lumo-read.938251}
export K=${LUMO_GUEST_KIT:-/var/tmp/lumo-perf/chip/kit}
export REFERENCE=${LUMO_REFERENCE:-$R/71c74ec} B=$R/base
cd "$TMPDIR"
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET XAUTHORITY SESSION_MANAGER LUMO_OTP_FUSES SSH_AUTH_SOCK
export LUMO_SHOW=0 SX7A_DISPLAY=0 PYTHONDONTWRITEBYTECODE=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
if [[ $runner == sideways_guest.py ]]; then
(
    cd "$release"
    read -r _ version sum <release.txt
    [[ $version =~ ^[a-f0-9]{12}$ && $sum =~ ^[a-f0-9]{64}$ ]]
    printf '%s  release.tar\n' "$sum" | sha256sum --check --quiet
    [[ $(tar -xOf release.tar tree/etc/version) == "$version" ]]
    echo "Lumo Player guest $version"
)
read -r _ version _ <"$release/release.txt"
else
    version=aaaaaaaaaaaa
fi
mkdir -p one/snap/emulator/build
cd one
export W=$PWD CTL=$PWD/bench SNAP=$PWD/snap DIVISOR=${DIVISOR:-1}
cp -a --reflink=auto "$E"/{hardware,native,sim,desktop,tools} snap/emulator/
cp -a --reflink=auto "$E"/build/{bench.so,engines} snap/emulator/build/
(cd snap/emulator/build/engines/programs; sha256sum --check --quiet SHA256SUMS)
cp -a --reflink=auto "$REFERENCE/tools" snap/
# The installed lab helpers refer to their original absolute paths. Run
# private copies of the closed network and its client for this guest.
mkdir snap/rig
cp "$B"/rig/closed/{access,world,session}.py "$B/rig/clean.py" "$R/rig/tv.py" snap/rig/
cp "$R/rig/session.py" snap/rig/board.py
cp "$S/rig/guest.py" snap/rig/
sed -i "s|/var/tmp/lumo-read.938251/rig/session.py|$SNAP/rig/board.py|g" snap/rig/session.py
sed -i "s|/var/tmp/lumo-read.938251/rig|$SNAP/rig|g" snap/rig/guest.py
grep -Fq "$SNAP/rig/board.py" snap/rig/session.py
grep -Fq "$SNAP/rig" snap/rig/guest.py
export XDG_RUNTIME_DIR=$W/rt XDG_CONFIG_HOME=$W/c XDG_DATA_HOME=$W/d XDG_CACHE_HOME=$W/k
export DBUS_SESSION_BUS_ADDRESS=unix:path=$W/rt/bus PULSE_SERVER=unix:$W/rt/audio
mkdir -m700 rt bench bench/{orders,answers}
touch bench/commands bench/lines.txt
printf 'SNAP=%s\nDIVISOR=%s\n' "$SNAP" "$DIVISOR" > bench/emulator.env
if [[ $runner == sideways_guest.py ]]; then
    python3 -B "$SNAP/emulator/tools/$runner" generate "$@"
fi
if [[ -z ${GUEST_PLACES:-} ]]; then
    exec 21<"$S/guests/place.2"
    flock -w 120 21
fi
sha256sum "$REFERENCE/cards/home.img" > before
cleanup_guest() {
    status=$?
    trap - EXIT
    if [[ -n ${g:-} ]]; then
        echo quit >> "$CTL/commands"
        for _ in {1..40}; do kill -0 "$g" 2>/dev/null || break; sleep .1; done
        kill -TERM "$g" 2>/dev/null || true
        wait "$g" || true
        if [[ "$status" -gt 1 ]]; then tail -12 bench/log; fi
    fi
    sha256sum --check --quiet before || exit 99
    exit "$status"
}
trap cleanup_guest EXIT
cp --reflink=auto "$REFERENCE/cards/home.img" card.img
chmod 600 card.img
ssh-keygen -q -t ed25519 -f ../guest -N '' -C disposable
umask 022
mkdir -p os/bin os/lumo data/lumo-extras
install -m755 "$K/first" os/bin/partition_mount.sh
if [[ $runner == sideways_guest.py ]]; then
    tar -xf "$release/release.tar" --exclude=tree/owner/authorized_keys --no-same-owner --same-permissions
    [[ -x tree/bin/lumo-player ]]
else
    cp -a --reflink=auto "$K/a/tree" tree
fi
[[ -d tree/owner && ! -L tree/owner && ! -L tree/owner/authorized_keys ]]
install -m644 ../guest.pub tree/owner/authorized_keys
install -m755 "$K/say" data/say
: > data/lumo-extras/cast.img
mv tree "os/lumo/r-$version"
ln -s "r-$version" os/lumo/current
umask 077
python3 -BI "$SNAP/rig/clean.py" card.img os data | cut -c1-55
echo "cable on" > bench/world
timeout --foreground -k 3s 420 python3 -B "$SNAP/emulator/tools/$runner" session "$SNAP/emulator/build/engines/programs" "$W/card.img" "$CTL" 21>&- > bench/log 2>&1 </dev/null & g=$!
for _ in {1..145}; do [[ -s bench/home && -s bench/leases ]] && break; kill -0 "$g" || exit 2; sleep .5; done
pid=$(cat bench/home)
[[ $(readlink /proc/"$pid"/ns/net) != $(readlink /proc/self/ns/net) ]]
timeout --foreground -k 3s 360 nsenter --target "$pid" --user --net --preserve-credentials --keep-caps 21>&- -- python3 -Bu "$SNAP/emulator/tools/$runner" run
