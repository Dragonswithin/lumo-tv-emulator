#!/bin/bash
set -euo pipefail
cd "$TMPDIR"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
export T=$PWD S=$E/study R=$PWD/asys
if [[ ! -f "$R/usr/lib/libgcc_s.so" ]]; then
    ln -sfn "$(find "$R" -name libgcc_s.so.1 | head -1)" "$R/usr/lib/libgcc_s.so"
fi
cat >"$T/cross" <<'CC'
#!/bin/sh
exec clang --target=armv7-linux-musleabihf -mcpu=cortex-a9 -fuse-ld=lld -Wl,--threads=4 --sysroot="$TMPDIR/asys" -L"$TMPDIR/asys/usr/lib" -L"$TMPDIR/asys/lib" -nostdlib -pie "$TMPDIR/asys/usr/lib/Scrt1.o" "$TMPDIR/asys/usr/lib/crti.o" "$@" -lc -lgcc_s "$TMPDIR/asys/usr/lib/crtn.o"
CC
chmod 755 "$T/cross"
# desktop-image.sh needs only the compiler wrapper.
[[ ${1:-} != wrapper ]] || exit 0
mkdir -p aroot/usr/local/bin
"$T/cross" -O2 -Wall -o aroot/usr/local/bin/meter "$S/meter.c"
"$T/cross" -O2 -Wall -o aroot/usr/local/bin/damage "$S/damage.c" -lX11 -lXdamage -lXfixes -lXtst
"$T/cross" -O2 -Wall -o aroot/usr/local/bin/wayprobe "$S/wayprobe.c" -lwayland-client -lxkbcommon
clang --target=armv7-linux-musleabihf -mcpu=cortex-a9 -fuse-ld=lld -Wl,--threads=4 \
    --sysroot="$R" -L"$R/usr/lib" -L"$R/lib" -nostdlib -fPIC -shared -O2 -Wall \
    -o aroot/usr/local/bin/shmbuf.so "$S/shmbuf.c" -lc
xml=aroot/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
wayland-scanner client-header "$xml" xdg.h
wayland-scanner private-code "$xml" xdg.c
"$T/cross" -I. -O2 -Wall -o aroot/usr/local/bin/resize "$S/resize.c" xdg.c -lwayland-client
