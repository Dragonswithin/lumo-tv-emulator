#!/bin/bash
# Single stock Xfce 4.20 session using Alpine's Wayland entry and the shim.
set -u
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland GDK_BACKEND=wayland QT_QPA_PLATFORM=wayland NO_AT_BRIDGE=1
export XDG_CONFIG_HOME="$HOME/.config" XDG_CACHE_HOME="$HOME/.cache"
unset DISPLAY WAYLAND_DISPLAY
mkdir -p .config/xfce4/xfconf/xfce-perchannel-xml Desktop
cp /etc/xdg/xfce4/panel/default.xml .config/xfce4/xfconf/xfce-perchannel-xml/xfce4-panel.xml
meter time
env LD_PRELOAD=/usr/local/bin/shmbuf.so startxfce4 --wayland >xfce.log 2>&1 &
pid=$!
export WAYLAND_DISPLAY=wayland-0
for ((i=0;i<130;i++)); do
    if [[ -S /run/user/wayland-0 ]] && wayprobe list >/dev/null; then break; fi
    kill -0 "$pid" 2>/dev/null || break
    sleep .08
done
meter time
if [[ -S /run/user/wayland-0 ]]; then
    sleep 10
    meter desktop list
    wlrctl toplevel list
    wayprobe shot xfce.ppm
fi
head -7 xfce.log
grep -Ei 'critical|aborted|[Aa]ssertion|failed to load|error|broken pipe' xfce.log|head -10
meter finish list
