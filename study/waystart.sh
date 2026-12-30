#!/bin/bash
# Diagnostic only. No preload. Keep the trace in the ephemeral guest home.
set -u
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland GDK_BACKEND=wayland WAYLAND_DISPLAY=wayland-0 NO_AT_BRIDGE=1
unset DISPLAY
mkdir -p .config/labwc
echo '<labwc_config><core><xwaylandPersistence>no</xwaylandPersistence></core></labwc_config>' >.config/labwc/rc.xml
log="$HOME/labwc.log"
strace -f -o "$HOME/labwc.calls" -e trace=memfd_create,open,openat,execve,shmget,ftruncate,fcntl64 labwc -d >"$log" 2>&1 &
spid=$!
for ((i=0;i<80;i++)); do
    test -S /run/user/wayland-0 && break
    kill -0 "$spid" || break
    sleep .1
done
sleep .3
tail -16 "$log"
grep -E 'memfd_create|/dev/shm|ftruncate|F_ADD_SEALS' labwc.calls | head -15
if ! test -S /run/user/wayland-0; then tail -8 labwc.calls; exit 1; fi
wayland-info >info
grep -E 'screencopy|capture|toplevel|virtual|output|width:|height:|wl_shm' info | head -24
echo "Weekend notes" >Weekend.txt
strace -f -o foot.calls -e trace=memfd_create,execve,fcntl64 foot -e /bin/sh -c 'echo Sample; sleep 45' >foot.log 2>&1 &
sleep 1
tail -7 foot.log
grep memfd foot.calls|head
strace -f -o gtk.calls -e trace=memfd_create,execve,fcntl64 dbus-run-session -- mousepad --disable-server "$HOME/Weekend.txt" >gtk.log 2>&1 &
sleep 5
tail -8 gtk.log
grep memfd gtk.calls|head
meter clients list
grim -t ppm way.ppm
tail -4 "$log"
