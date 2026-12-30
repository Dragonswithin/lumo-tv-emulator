#!/bin/bash
# Start as the private desktop uid, with the bridge on a separate channel.
set -eu
(( $# == 4 || $# == 5 )) || exit 2
[[ $1 == auto || $1 == 1280 || $1 == 1920 ]]
[[ $2 =~ ^[A-Za-z0-9_-]{1,64}$ && $3 =~ ^[A-Za-z0-9_-]{0,64}$ ]]
[[ $4 == 12 || $4 == 24 ]]
# Only the POSIX rule syntax used by Base's clock table. Never accept a
# zoneinfo path. Transition hours may extend beyond the day, e.g. /50.
name='([A-Z]{3,6}|<[+-](0[0-9]|1[0-4])([0-5][0-9])?>)'
offset='-?(([0-9]|1[0-3])(:[0-5][0-9])?|14)'
change='M([1-9]|1[0-2])[.][1-5][.][0-6](/-?([0-9]|[1-9][0-9]|1[0-5][0-9]|16[0-7])(:[0-5][0-9])?)?'
rule="^${name}${offset}(${name}(${offset})?,${change},${change})?$"
zone=${5-UTC0}
[[ ${#zone} -le 96 && $zone =~ $rule ]] || exit 2
export TZ="$zone"
if [[ -z ${DBUS_SESSION_BUS_ADDRESS:-} ]]; then
    exec dbus-run-session -- /bin/bash "$0" "$@"
fi
umask 077
export XKB_DEFAULT_LAYOUT="$2" XKB_DEFAULT_VARIANT="$3"
# A full Home must not keep the desktop shut: its own settings are written
# again at every start, and a failed write ends nothing.
source /usr/local/bin/lumo-profile || :
labwc &
export LABWC_PID=$!
for ((i=0;i<120;i++)); do
    [[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]] && break
    kill -0 "$LABWC_PID"
    sleep .05
done
[[ -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]]
if [[ $desktop_width == 1920 ]]; then wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz; fi
pcmanfm-qt --profile=lxqt --desktop &
lxqt-panel &
# Says once that Home is almost full, and ends.
[[ ! -x /usr/local/bin/desktop-settings ]] ||
    /usr/local/bin/desktop-settings -stylesheet="$HOME/.config/lumo.qss" --space &
sleep 1
touch "$XDG_RUNTIME_DIR/lumo-ready"
wait "$LABWC_PID"
