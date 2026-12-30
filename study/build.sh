#!/bin/bash
set -eu
export S="$E/study"
cd "$TMPDIR"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
cc=(clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -fuse-ld=lld --gcc-toolchain="$PWD/sysroot/usr" --sysroot="$PWD/sysroot" -Wl,--threads=4 -Wall -O2)
flags=()
if [[ ${EXTRA:-0} == 1 ]]; then flags=(-DDESKTOP); fi
"${cc[@]}" "${flags[@]}" -static -o cage "$E/study/cage.c"
"${cc[@]}" -o desktopfs/usr/local/bin/meter "$S/meter.c"
if [[ -d web-data ]]; then "${cc[@]}" -static -o web-data/web "$S/web.c"; fi
if [[ -d aroot/usr/local/bin ]]; then
    "${cc[@]}" -o aroot/usr/local/bin/wpewindow "$S/wpewindow.c" -ldl
fi
"${cc[@]}" -o damage "$E/study/damage.c" -lX11 -lXdamage -lXfixes -lXtst
install damage desktopfs/usr/local/bin/
for app in grep egrep awk sed find which head tail dirname basename xargs sort rev cut tr gzip gunzip; do
  if [[ ! -L desktopfs/bin/$app && ! -e desktopfs/usr/bin/$app && ! -e desktopfs/bin/$app ]]; then ln -s busybox desktopfs/bin/"$app"; fi
done
