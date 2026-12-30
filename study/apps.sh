#!/bin/bash
set -u
name=$1 w=$2 h=$3 mode=$4
log=$HOME/apps.log
: > "$log"
files=xfe
timeout=10
[[ -d /mnt/session ]] && timeout=90
if [[ $name == xfce || $name == xfwm ]]; then
    xfwm4 --compositor=off >> "$log" 2>&1 &
    xfsettingsd --no-daemon >> "$log" 2>&1 &
    [[ $name == xfce ]] && xfdesktop >> "$log" 2>&1 &
    [[ $name == xfce ]] && xfce4-panel >> "$log" 2>&1 &
    [[ $name == xfce ]] && files=thunar
else
    icewm >> "$log" 2>&1 &
    [[ $mode == control ]] && files=pcmanfm
fi
xsetroot -solid '#17334c' >> "$log" 2>&1
damage first 5; meter time
damage wm "$timeout" || { head -12 "$log"; exit 1; }
if [[ $name == xfce ]]; then damage wait xfce4-panel 6; fi
meter time
sleep 1
meter desktop list
"$files" "$HOME/Samples" >> "$log" 2>&1 &
if ! damage wait "$files" "$timeout"; then damage list; head -18 "$log"; exit 1; fi
meter time
sleep .5
meter files list
if [[ $mode == control || $name == xfce ]]; then
    mousepad --disable-server "$HOME/Samples/Weekend.txt" >> "$log" 2>&1 &
else
    xfw "$HOME/Samples/Weekend.txt" >> "$log" 2>&1 &
fi
if ! damage wait weekend "$timeout"; then damage list; head -18 "$log"; exit 1; fi
meter time
sleep .4
if [[ $w = 1920 ]]; then
    damage move "$files" 80 134 784 670
    damage move weekend 934 134 830 744
else
    damage move "$files" 30 65 520 518
    damage move weekend 600 65 610 549
fi
sleep .4
damage list
meter editor list
damage shot "$name.ppm"
if [[ $mode == pilot ]]; then tail -14 "$log"; exit; fi
xterm -fa 'DejaVu Sans Mono' -fs 11 -title FieldNotes -geometry 56x9+45+410 -e /bin/bash -c 'echo "Sample desk"; sleep 240' >> "$log" 2>&1 &
damage wait FieldNotes 5
sleep .5
damage focus weekend
meter work list
meter ticks; sleep 3; meter ticks
meter ticks
case $mode in
    fast) HZ60=1 damage drag weekend 180 ;;
    slide|control) damage slide weekend 90 ;;
    *) damage drag weekend 90 ;;
esac
meter ticks
if [[ $w == 1920 ]]; then damage move weekend 934 134 830 744; else damage move weekend 600 65 610 549; fi
if [[ $mode == fast ]]; then HZ60=1 damage scroll weekend 180; else damage scroll weekend 90; fi
tail -10 "$log"
meter finish
