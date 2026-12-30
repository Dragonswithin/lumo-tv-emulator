#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Private ARM and LocalLink exercise. No host Bluetooth interface or uplink.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
[[ ${TMPDIR:-} == /var/tmp/project-step.* && -O $TMPDIR && ! -L $TMPDIR && $(stat -c %a "$TMPDIR") == 700 ]] ||
    { echo 'Run through ~/AIControl/scripts/project_step.py' >&2; exit 2; }
tv=${LUMO_TV:-$PWD/../lumo-tv}
phone=${LUMO_SOURCES:-$tv/sources}/phone
[[ -f $tv/home/hid_lab.py && -f $phone/bumble/controller.py ]] ||
    { echo 'Need Lumo TV home/hid_lab.py and its locked Bumble sources.' >&2; exit 2; }
[[ -x build/engines/programs/qemu-system-arm && -f build/bench.so ]] ||
    { echo 'Build the emulator bench and M60 engines first.' >&2; exit 2; }
umask 077
ulimit -c 0
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET XAUTHORITY SESSION_MANAGER LUMO_OTP_FUSES PYTHONOPTIMIZE
export HOME=$TMPDIR PYTHONPATH="$tv/home:$phone" PYTHONDONTWRITEBYTECODE=1
export XDG_RUNTIME_DIR=$TMPDIR XDG_CONFIG_HOME=$TMPDIR/config XDG_CACHE_HOME=$TMPDIR/cache XDG_DATA_HOME=$TMPDIR/data
export DBUS_SESSION_BUS_ADDRESS="unix:path=$TMPDIR/bus" PULSE_SERVER="unix:$TMPDIR/audio" QT_QPA_PLATFORM=offscreen
if [[ ${1:-} == --devices ]]; then
    python3 -Bs -m unittest tests.test_le_gamepad tests.test_le_privacy tests.test_le_reconnect \
        tests.test_le_accessories.AccessoryTest.test_reject_only_the_first_saved_bond
    exec timeout --foreground -k 5s 90 python3 -Bsu -m tests.devices_guest
fi
tools/check-models.sh tests/sx7a_network.c tests/sx7a_hci.c
python3 -Bs -m unittest tests.test_network.Radio tests.test_network.Status.test_usb_reset_after_enumeration_even_while_offline tests.test_le_accessories
timeout --foreground -k 5s 90 python3 -Bsu -m tests.le_guest
if [[ ${1:-} == --classic ]]; then
    python3 -Bs -m unittest tests.test_classic_controller tests.test_classic_hid tests.test_classic_audio
    timeout --foreground -k 5s 90 python3 -Bsu -m tests.classic_guest
fi
