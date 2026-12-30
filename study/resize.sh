#!/bin/bash
set -eu
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 WAYLAND_DISPLAY=wayland-0
labwc >during.log 2>&1 &
pid=$!
for ((i=0;i<90;i++)); do [[ ! -S /run/user/wayland-0 ]] || break; sleep .1; done
env LD_PRELOAD=/usr/local/bin/shmbuf.so resize
sleep .3
kill -0 "$pid"
swaybg -c '#17334c' >after.log 2>&1 &
sleep .4
wayprobe shot after.ppm
tail -5 during.log
kill -0 "$pid" && echo "Same labwc process alive, new screen captured"
