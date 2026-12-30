#!/bin/bash
# Feed only the test controller's final local frame to this desktop user.
# Guest command: /data/web 610 --lwe | /data/cage 610 /usr/local/bin/webpage.sh
set -eu
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-0
unset DISPLAY
labwc </dev/null >"$XDG_RUNTIME_DIR/labwc.log" 2>&1 &
pid=$!
for ((i=0;i<100;i++)); do
    [[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]] && break
    kill -0 "$pid" || { tail "$XDG_RUNTIME_DIR/labwc.log"; exit 1; }
    sleep .1
done
[[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]]
/wpe/usr/lib/ld-linux-armhf.so.3 --library-path /wpe/usr/lib/arm-linux-gnueabihf \
    /usr/local/bin/wpewindow --lwe
