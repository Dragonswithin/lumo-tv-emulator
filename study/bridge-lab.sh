#!/bin/bash
# Populate a private guest. These additions never enter the installable root.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
S="$E/study"
bin="$CARGO_TARGET_DIR/armv7-alpine-linux-musleabihf/release/examples"
d=bench-add/desktop/usr/local/bin
mkdir -p "$d"

cp "$bin/guest" "$d/bridge-guest"
cp "$S/profile.sh" "$d/lumo-profile"
cp "$S/return.sh" "$d/lumo-return"
cp desktop-settings latency-client "$d/"
chmod 755 "$d/lumo-return"
cp "$S/terminal.sh" term-echo usr/bin/wev "$d/"
for name in visit lxqt session latency; do
    cp "$bin/$name" "bench-add/bridge-$name"
    patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
        --set-rpath /data/desktop/lib:/data/desktop/usr/lib "bench-add/bridge-$name"
done
# Test window placement and text. There are no sample files in the real launcher.
cat >demo-init <<'SH'
mkdir -p "$HOME"/Samples/{Archive,Documents,Music,Photos,Projects,Pictures} "$HOME/Desktop/Projects"
ln -sfn "$HOME/Samples" "$HOME/Desktop/Samples"
printf '%s\n' 'Weekend in the hills' '' 'Saturday' '  08:30   Lakeside café' '  10:00   North ridge' '  12:30   Birch grove' '' 'Sunday' '  11:00   Picnic at the lake' '  15:45   Train home' >"$HOME/Samples/Weekend.txt"
pcmanfm-qt --profile=lxqt "$HOME/Samples" &
wait_window(){
    for ((n=0;n<200;n++)); do
        grep -Fq "[map] identifier=$1," /run/user/placements && return 0
        sleep .075
    done
    exit 1
}
wait_window pcmanfm-qt
corepad "$HOME/Samples/Weekend.txt" &
echo $! >/run/user/sample-pid
wait_window cc.cubocore.CorePad
SH
sed -e 's@^labwc \&@labwc -d >/run/user/placements 2>\&1 \&@' \
    -e '/^lxqt-panel \&/r demo-init' "$S/session.sh" >"$d/lumo-session"
chmod 755 "$d/lumo-session" "$d/lumo-profile" "$d/term-echo"
[[ ${BROWSER:-0} == 1 ]] || exit 0
b=bench-add/browser-root
mkdir -p "$b"/{profile,cookies,downloads}
chmod 700 "$b"/{profile,cookies,downloads}
cp -a --reflink=auto web-data/lumo-extras "$b/"
cp wpe-build/launch "$b"/lumo-extras/web/
for name in WPEWebProcess WPENetworkProcess; do
    cp wpe-build/relay "$b/lumo-extras/web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/$name"
done
chmod 755 "$b/lumo-extras/web/launch" "$b"/lumo-extras/web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/WPE*Process
