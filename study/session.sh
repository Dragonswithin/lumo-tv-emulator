#!/bin/bash
# Start as the private desktop uid, with the bridge on a separate channel.
set -eu
[[ $1 == 1280 || $1 == 1920 ]]
[[ $2 =~ ^[A-Za-z0-9_-]{1,64}$ && $3 =~ ^[A-Za-z0-9_-]{0,64}$ ]]
[[ $4 == 12 || $4 == 24 ]]
if [[ -z ${DBUS_SESSION_BUS_ADDRESS:-} ]]; then
    exec dbus-run-session -- /bin/bash "$0" "$@"
fi
umask 077
export XKB_DEFAULT_LAYOUT="$2" XKB_DEFAULT_VARIANT="$3"
source /usr/local/bin/lumo-profile
labwc &
export LABWC_PID=$!
for ((i=0;i<120;i++)); do
    [[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]] && break
    kill -0 "$LABWC_PID"
    sleep .05
done
[[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]]
if [[ $1 == 1920 ]]; then wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz; fi
pcmanfm-qt --profile=lxqt --desktop &
lxqt-panel &
sleep 1
touch "$XDG_RUNTIME_DIR/lumo-ready"
wait "$LABWC_PID"
