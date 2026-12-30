#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# One headless guest start of the desktop image, then checks and numbers.
#
# Under project_step.py: image-guest.sh IMAGE [CHECK...] (a desktop.squashfs
# from prepare.sh desktop; CHECK is start, pauses, measure or apps, default the
# first three). "apps" runs study/desk.steps, or the file in $LUMO_DESK_STEPS:
# one desktop session per "session NAME" line; "session NAME full" removes the
# file "gross" that its steps fill Home with. "session NAME disk" and every
# session after it have Home on ext4 (disk-init.sh), which stays as the session
# left it; after each, the files at the top of Home are listed with a checksum. Rebuilds the same inputs in scratch for the tools the
# test programs compile against and stops unless that build equals IMAGE.
# "open", alone, times how lumo-tv's owner opens the images named in
# $LUMO_OPEN from $LUMO_OPEN_DIR (see image-owner.sh); two fit a guest.
# Unpacks IMAGE as the guest's desktop, adds only test programs and synthetic
# pages, then runs "browse --start" (desktop paints, two local tabs),
# "browse --pauses" (desktop frozen twice while the first frame is due) and
# image-measure.sh (start time and memory).
# The guest comes from study/guest.sh and the private rig it names; this
# script reads nothing of the rig's cards. Logs and the screen shot go to
# $LUMO_GUEST_OUT when set. No network in the guest, no sound, no window.
set -euo pipefail
umask 022
[[ $# -ge 1 ]] || { echo "usage: image-guest.sh IMAGE [CHECK...]" >&2; exit 2; }
image=$(realpath -e -- "$1")
shift
checks=("$@")
((${#checks[@]})) || checks=(start pauses measure)
S=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
E=${S%/study}
export S E
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
rig=${LUMO_GUEST_SLOTS:-$HOME/.local/share/lumo-tv/handover-2026-12-28/scratch}
store=${LUMO_DESKTOP_INPUTS:-$HOME/.local/share/lumo-tv/desktop-inputs}
command -v unsquashfs >/dev/null

bash "$S/desktop-image.sh" "$TMPDIR/again" >log.image
cmp "$image" again/desktop.squashfs || { echo "IMAGE differs from a build of this checkout" >&2; exit 1; }
echo "image $(sha256sum "$image" | cut -d' ' -f1)"

# The image is the desktop; its web engine moves to where the owner binds it.
rm -rf desktop-extra/root
unsquashfs -q -n -no-xattrs -d desktop-extra/root "$image" >log.unpack
b=bench-add/browser-root
mkdir -p $b/desktop/{profile,cookies,Downloads} $b/lumo-extras
chmod 755 $b $b/desktop $b/lumo-extras
chmod 700 $b/desktop/{profile,cookies,Downloads}
if [[ ${checks[*]} == open ]]; then
    # Only the packed images: the unpacked tree would not fit beside them.
    mkdir -p bench-add/images
    for name in ${LUMO_OPEN:?}; do cp "${LUMO_OPEN_DIR:?}/$name" bench-add/images/; done
    cp "$LUMO_OPEN_DIR"/{lumo-desktop,visit} bench-add/
    chmod 755 bench-add/{lumo-desktop,visit}
    rm -rf desktop-extra/root/*
    mkdir -p desktop-extra/root/usr/local/bin
fi
[[ ! -d desktop-extra/root/usr/lib/lumo-web ]] ||
mv desktop-extra/root/usr/lib/lumo-web $b/lumo-extras/web
python3 -B "$S/browser.py" "$TMPDIR/web-data" >log.pages
cp -a web-data/lumo-extras/web-apps $b/lumo-extras/
install -m644 "$S/gestures.html" $b/lumo-extras/web-apps/desk/assets/index.html

# Test programs only: compositor cage, input probe, meter, owner driver.
clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -fuse-ld=lld --gcc-toolchain="$PWD/sysroot/usr" \
    --sysroot="$PWD/sysroot" -Wl,--threads=4 -Wall -O2 -DDESKTOP -static -o cage "$S/cage.c"
mkdir -p aroot/usr/local/bin bench-add/desktop/usr/local/bin desktopfs
./cross -O2 -Wall -o aroot/usr/local/bin/meter "$S/meter.c"
./cross -O2 -Wall -o aroot/usr/local/bin/wayprobe "$S/wayprobe.c" \
    -L"$PWD/desktop-extra/root/usr/lib" -lwayland-client -lxkbcommon
cp aroot/usr/local/bin/wayprobe bench-add/desktop/usr/local/bin/
bsdtar -xOf deb/busybox-static_*.deb 'data.tar.*' | bsdtar -C desktopfs --no-same-owner -xf -
cp "$store"/samples/Sample.{png,jpg} .
(cd "$store/samples" && sha256sum --quiet -c SHA256SUMS)
CARGO_HOME=$store/cargo CARGO_TARGET_DIR=$TMPDIR/target bash "$S/bridgebuild.sh" --locked --example browse --example desk >log.driver 2>&1
for name in browse desk; do
    install -m755 "target/armv7-alpine-linux-musleabihf/release/examples/$name" "bench-add/$name"
    patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
        --set-rpath /data/desktop/lib:/data/desktop/usr/lib "bench-add/$name"
done


# Logs and screen shots so far, as PNG.
save() {
    local shot
    mkdir -p "$LUMO_GUEST_OUT"
    cp log.* "$LUMO_GUEST_OUT/" 2>/dev/null || :
    for shot in shots/*.ppm; do
        [[ ! -s $shot ]] || magick "$shot" "$LUMO_GUEST_OUT/$(basename "${shot%.ppm}").png" || echo "no picture in $shot"
    done
}

# Each session is one guest command: the driver runs its steps and ends.
apps() {
    local steps=${LUMO_DESK_STEPS:-$S/desk.steps} name full
    bash "$S/ask.sh" '/data/busybox sh -ec "b=/data/busybox; \$b mkdir -p /data/shots
        \$b cp /data/desktop/Sample.png /data/desktop/home/Home/
        \$b chown 7349:7349 /data/desktop/home/Home/Sample.png
        \$b mount -t tmpfs -o size=200m tmpfs /data/shots"' </dev/null
    : >log.apps
    local disk=
    while read -r name full; do
        if [[ $full == disk && -z $disk ]]; then
            bash "$S/ask.sh" '/data/busybox sh -s' <"$S/disk-init.sh" 2>&1 | tee -a log.apps
            disk=1
        fi
        awk -v n="$name" '$1=="session" {on=$2==n; next} on' "$steps" >steps
        echo "session $name"
        local run='/data/desk /data/desktop /data/steps /data/shots'
        # The steps of a "full" session fill /data, Home's disk; give it back afterwards.
        [[ $full != full ]] || run="$run
            /data/busybox df -k /data | /data/busybox tail -1
            /data/busybox rm -f /data/desktop/home/Home/gross"
        { echo "session $name"; bash "$S/ask.sh" "/data/busybox cat >/data/steps" <steps
          bash "$S/ask.sh" "$run" </dev/null || echo "failed session $name"; } 2>&1 | tee -a log.apps
        [[ -z $disk ]] || bash "$S/ask.sh" '/data/busybox sh -c "cd /data/desktop/home/Home
            /data/busybox md5sum *.txt probe/*/* 2>/dev/null
            /data/busybox ls -A probe/* 2>/dev/null
            /data/busybox head -c 40 .config/lumo-desktop.conf 2>/dev/null
            /data/busybox find .config -type f -size 0; /data/busybox ls -A"' </dev/null 2>&1 | tee -a log.apps
        # Out at once, so that a run cut short keeps what it saw.
        bash "$S/ask.sh" '/data/busybox tar -cf - -C /data/shots .' </dev/null >shots.tar || :
        mkdir -p shots && tar -xf shots.tar -C shots && bash "$S/ask.sh" '/data/busybox sh -c "/data/busybox rm /data/shots/*"' </dev/null || :
        [[ -z ${LUMO_GUEST_OUT:-} ]] || save
    done < <(awk '$1=="session" {print $2, $3}' "$steps")
}

guest=
finish() {
    touch stop
    [[ -z $guest ]] || wait "$guest" || :
    [[ ! -d one ]] || chmod -R u+w one
}
trap finish EXIT
EXTRA=1 bash "$rig/guest.sh" browser 1 bash "$S/guest.sh" >log.guest 2>&1 &
guest=$!
for ((i = 0; i < 4800; i++)); do
    [[ ! -f ready ]] || break
    kill -0 "$guest" 2>/dev/null || { tail -20 log.guest >&2; exit 1; }
    sleep .5
done
[[ -f ready ]]
echo "guest ready after $((i / 2)) s"
[[ ${checks[*]} == open ]] || bash "$S/ask.sh" '/data/busybox sh -s' <"$S/browser-init.sh"
failed=0
for mode in "${checks[@]}"; do
    if [[ $mode == apps ]]; then
        apps
        continue
    fi
    if [[ $mode == open ]]; then
        # The first open makes Home, so it runs once before the timed ones.
        read -r first _ <<<"$LUMO_OPEN"
        bash "$S/ask.sh" "/data/busybox sh -s $first" <"$S/image-open.sh" 2>&1 | tee log.first || failed=1
        for name in $LUMO_OPEN; do
            bash "$S/ask.sh" "/data/busybox sh -s $name" <"$S/image-open.sh" 2>&1 | tee "log.open-$name" ||
                failed=1
        done
        continue
    fi
    if [[ $mode == measure ]]; then
        bash "$S/ask.sh" '/data/busybox sh -s' <"$S/image-measure.sh" >log.measure 2>&1 || failed=1
        cat log.measure
        continue
    fi
    rc=0
    bash "$S/ask.sh" "/data/browse /data/browser-root /data/desktop --$mode" </dev/null >"log.$mode" 2>&1 || rc=$?
    bash "$S/ask.sh" '/data/busybox cat /data/desktop/home/Home/browser-check' </dev/null >>"log.$mode" 2>&1 || :
    bash "$S/ask.sh" '/data/busybox grep -E "^(window-|QWayland|paint=)" /data/desktop/home/Home/browser-log' \
        </dev/null >>"log.$mode" 2>&1 || :
    echo "--$mode exit=$rc"
    grep -E '^(pause step|window-|QWayland|both tabs)' "log.$mode" || :
    echo "paint lines: $(grep -c '^paint=' "log.$mode" || :)"
    [[ $rc == 0 ]] || { failed=1; tail -15 "log.$mode"; }
done
rm -f browser.ppm
[[ " ${checks[*]} " != *' start '* && " ${checks[*]} " != *' measure '* ]] ||
    bash "$S/ask.sh" '/data/busybox cat /data/desktop/home/Home/browser.ppm' </dev/null >browser.ppm || :
if [[ -n ${LUMO_GUEST_OUT:-} ]]; then
    save
    [[ ! -s browser.ppm ]] || magick browser.ppm "$LUMO_GUEST_OUT/browser.png"
fi
exit $failed
