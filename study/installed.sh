#!/bin/bash
# Confirm image decoding and navigation with the installed Wayland set only.
set -eu
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 WAYLAND_DISPLAY=wayland-0
export XDG_SESSION_TYPE=wayland
mkdir -p .config/swayimg
echo '-- Use still images' >.config/swayimg/init.lua
labwc >probe.log 2>&1 &
for ((i=0;i<90;i++)); do test -S /run/user/wayland-0 && break; sleep .1; done
swayimg /Sample.jpg >jpeg.log 2>&1 &
pid=$!
sleep 1.5
wayprobe shot jpeg.ppm
kill "$pid"
wait "$pid" || :
tail -3 jpeg.log
./files >move.log 2>&1 &
sleep 1
wayprobe key Right
sleep .6
wayprobe shot folder.ppm
meter active list
