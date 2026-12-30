#!/bin/bash
# Run through /data/cage 610 -s. Trace the applications individually.
set -eu
export DISPLAY=:1 SHELL=/bin/bash FB=/tmp/fb/Xvfb_screen0
mkdir -p /tmp/fb Samples .icewm
echo 'Theme="CrystalBlue/default.theme"' > .icewm/theme
echo 'ShowTaskBar=1' >.icewm/preferences
echo 'An afternoon by the lake' >Samples/Weekend.txt
Xvfb :1 -screen 0 1280x720x24 -fbdir /tmp/fb -nolisten tcp -noreset -extension GLX >xvfb.log 2>&1 &
for ((i=0;i<100;i++)); do damage ready 2>/dev/null && break; sleep .1; done
trace(){
    local label=$1
    shift
    strace -f -o "$HOME/$label.trace" -e trace=execve,open,openat,memfd_create "$@" >"$label.log" 2>&1 &
}
trace icewm icewm
damage wm 25
trace xfe xfe "$HOME/Samples"
damage wait xfe 20
trace xfw xfw "$HOME/Samples/Weekend.txt"
damage wait Weekend 20
trace xterm xterm -fa 'DejaVu Sans Mono' -title TrialTerm -e /bin/bash -c 'echo "Documents"; sleep 90'
damage wait TrialTerm 15
for ext in png jpg; do
    trace "$ext" "${1:-xfi}" "/Sample.$ext"
    sleep 2
    damage list
    damage shot "$ext.ppm"
    tail -4 "$ext.log"
done
meter clients list
for item in icewm xfe xfw xterm png jpg; do
    echo "$item"
    grep 'execve(' "$item.trace" | head -1
    grep -E 'memfd_create|glycin|libgdk_pixbuf|Sample[.](png|jpg)' "$item.trace" | head -12
    grep -c 'memfd_create(' "$item.trace" || :
done
