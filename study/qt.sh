#!/bin/bash
# Run inside the measurement guest, without the optional launcher.
set -eu
export LUMO_TILE_SAMPLE=1
source /usr/local/bin/lumo-profile
mkdir -p Samples/{Documents,Pictures,Music,Archive,Projects}
printf '%s\n' 'Weekend in the hills' '====================' '' 'Saturday' '  08:30   Meet at the station' '  10:00   Ridge trail' '  12:30   Picnic at the lake' '' 'Sunday' '  09:00   Farmers market' '  11:30   Train home' '' 'To bring' '  Water, lunch, camera, walking shoes' '' 'Trail notes' '-----------' >Samples/Weekend.txt
for ((i=1;i<=900;i++)); do printf '%03d  Mile %04d  |  %s  |  elevation %03d m\n' "$i" "$((i*3))" 'Creek and woodland' "$((i*13%520))"; done >>Samples/Weekend.txt
echo -e 'Stop,Time\nStation,08:30\nLake,12:30' >Samples/Timetable.csv
echo 'Pine ridge, south path and lake.' >Samples/Route.txt
echo 'Morning light / North shore' >Samples/Photos.txt
mkdir -p Desktop/Projects; ln -sfn "$HOME/Samples" Desktop/Samples
echo "A day in the hills" >Desktop/Notes.txt
cat >qt-session <<'EOF'
set -u
w=$1
mode=${2:-preview}
export QT_FONT_DPI=96
meter time
labwc -d >q-lab 2>&1 &
export LABWC_PID=$!
for ((i=0;i<100;i++)); do
    if test -S /run/user/wayland-0 && wayprobe list >/dev/null; then break; fi
    sleep .08
done
meter time
if [[ $w == 1920 ]]; then wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz || exit 1; fi
if [[ $w == 1920 ]]; then export QT_SCALE_FACTOR=1.5; fi
pcmanfm-qt --profile=lxqt --desktop >q-desktop 2>&1 &
lxqt-panel >q-panel 2>&1 &
for ((i=0;i<120;i++)); do grep -qi 'panel backend:' q-panel && break; sleep .05; done
meter time
sleep .6
meter desktop list
pcmanfm-qt --profile=lxqt "$HOME/Samples" >q-files 2>&1 &
for ((i=0;i<180;i++)); do grep -q 'identifier=pcmanfm-qt, title=Samples' q-lab && break; sleep .06; done
meter time
sleep .6
meter files list
corepad "$HOME/Samples/Weekend.txt" >q-editor 2>&1 &
for ((i=0;i<150;i++)); do grep -q 'identifier=cc.cubocore.CorePad' q-lab && break; sleep .06; done
meter time
sleep .6
meter editor list
export PS1='Home $ '
qterminal -e /bin/bash --norc >q-term 2>&1 &
for ((i=0;i<130;i++)); do grep -q 'identifier=qterminal' q-lab && break; sleep .06; done
sleep .7
meter work list
if command -v wlrctl >/dev/null; then wlrctl toplevel list; fi
wayprobe shot qt.ppm
if [[ $w == 1920 ]]; then hover=875; else hover=585; fi
wayprobe menu 24 "$((w*9/16-23))" "$hover" menu.ppm
if [[ $mode = run ]]; then
    wayprobe key Escape
    sleep .6
    if [[ $w == 1920 ]]; then x=1350 y=111
    else x=875 y=84; fi
    wayprobe click "$x" "$y"
    sleep .8
    meter ticks
    sleep 3
    meter ticks
    meter ticks
    wayprobe drag "$x" "$y" 180 60
    meter ticks
    wayprobe scroll "$x" "$((y+190))" 180 60
    wayprobe shot last.ppm
    meter finish
fi
if [[ $mode = exit ]]; then
    wayprobe click 84 "$((w*9/16-19))"
    sleep .65
    if ! kill -0 "$LABWC_PID" 2>/dev/null; then echo "Return to Hub closed labwc"; else echo "Menu did not exit"; fi
fi
if [[ $mode = bridge ]]; then
    wayprobe key Escape
    bridge-guest bridge.ppm 60
    echo "Bridge result $?"
fi
for n in q-{desktop,panel,files,editor,term}; do echo "$n"; head -5 "$n"; done
grep -E '\[map\]|layer-shell' q-lab |tail -12
EOF
exec dbus-run-session -- bash qt-session "$@"
