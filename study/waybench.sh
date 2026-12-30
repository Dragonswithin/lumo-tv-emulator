#!/bin/bash
# bash -s files|qt WIDTH pilot|run|quick|picture. No graphical X clients.
set -u
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=wayland QT_QPA_PLATFORM=wayland
export XDG_CURRENT_DESKTOP=labwc QT_QUICK_BACKEND=software NO_AT_BRIDGE=1
export EDITOR=nano SHELL=/bin/bash XDG_CONFIG_HOME="$HOME/.config" XDG_CACHE_HOME="$HOME/.cache"
unset DISPLAY
mkdir -p .config/{labwc,yambar,swayimg} .cache Samples/{Documents,Pictures,Music,Archive,Projects}
mkdir -p .config/yazi
printf '%s\n' '[mgr]' 'ratio = [0, 3, 2]' >.config/yazi/yazi.toml
printf '%s\n' 'set titlecolor bold,white,blue' 'set keycolor cyan' 'set statuscolor brightwhite,blue' > .nanorc
echo '-- No video or slideshow' > .config/swayimg/init.lua
printf '%s\n' 'Weekend in the hills' '====================' '' 'Saturday' '  08:30   Meet at the station' '  10:00   Ridge trail' '  12:30   Picnic at the lake' '' 'Sunday' '  09:00   Farmers market' '  11:30   Train home' '' 'To bring' '  Water, lunch, camera, walking shoes' '' 'Trail notes' '-----------' >Samples/Weekend.txt
for ((i=1;i<=900;i++)); do printf '%03d  Mile %04d  |  %s  |  elevation %03d m\n' "$i" "$((i*3))" 'Creek and woodland' "$((i*13%520))"; done >>Samples/Weekend.txt
echo -e 'Stop,Time\nStation,08:30\nLake,12:30' >Samples/Timetable.csv
echo 'Pine ridge, south path and lake.' >Samples/Route.txt
echo 'Morning light / North shore' >Samples/Photos.txt
echo 'Lake loop' >Samples/Archive/Lake.txt
echo 'Station path' >Samples/Archive/Station.txt
echo 'Spring trip' >Samples/Archive/Spring.txt
cat >.config/yambar/config.yml <<'YAML'
bar:
  height: 40
  location: top
  background: 10263bff
  foreground: f5f8ffff
  font: DejaVu Sans:size=12
  left:
    - label:
        content:
          - string: {text: "    Files    ", foreground: 8be2d1ff, on-click: /home/test/files}
          - string: {text: "    Editor    ", on-click: /home/test/editor}
          - string: {text: "    Terminal    ", on-click: /home/test/terminal}
  right:
    - clock:
        content: {string: {text: "{date}     {time}    "}}
YAML
cat >session <<'EOF'
set -u
name=$1; width=$2; mode=$3
lib=/usr/local/bin/shmbuf.so
export LD_FOOT=$lib
if [[ $width == 1920 ]]; then
    fx=78 ex=948 y=123 fw=800 fh=691 ew=866 eh=762 font=14
else
    fx=28 ex=610 y=81 fw=533 fh=505 ew=610 eh=542 font=11
fi
fm=Files ed=Editor
if [[ $name == qt ]]; then fm=pcmanfm-qt ed=org.xfce.mousepad; fi
cat >.config/labwc/rc.xml <<XML
<labwc_config>
  <core><xwaylandPersistence>no</xwaylandPersistence></core>
  <theme><font><name>DejaVu Sans</name><size>12</size></font></theme>
  <windowRules>
    <windowRule identifier="$fm" serverDecoration="yes">
      <action name="ResizeTo" width="$fw" height="$fh"/><action name="MoveTo" x="$fx" y="$y"/>
    </windowRule>
    <windowRule identifier="$ed" serverDecoration="yes">
      <action name="ResizeTo" width="$ew" height="$eh"/><action name="MoveTo" x="$ex" y="$y"/>
    </windowRule>
    <windowRule identifier="Terminal"><action name="MoveTo" x="42" y="380"/></windowRule>
  </windowRules>
</labwc_config>
XML
if [[ $name == qt ]]; then
    echo 'exec pcmanfm-qt "$HOME/Samples"' >files
    echo 'exec mousepad --disable-server "$HOME/Samples/Weekend.txt"' >editor
else
    echo "exec env LD_PRELOAD=$lib foot -a Files -T Files -t xterm-256color -f 'DejaVu Sans Mono:size=$font' -o initial-window-size-pixels=${fw}x${fh} yazi '$HOME/Samples'" >files
    echo "exec env LD_PRELOAD=$lib foot -a Editor -T Editor -t xterm-256color -f 'DejaVu Sans Mono:size=$font' -o initial-window-size-pixels=${ew}x${eh} nano -m '$HOME/Samples/Weekend.txt'" >editor
fi
echo "exec env LD_PRELOAD=$lib PS1='sample $ ' foot -a Terminal -T Terminal -t xterm-256color -o initial-window-size-pixels=430x160 /bin/bash --norc" >terminal
for file in files editor terminal; do sed -i '1i#!/bin/bash' "$file"; chmod 700 "$file"; done
wait_for(){
    for ((i=0;i<110;i++)); do
        grep -Fq "[map] identifier=$1," lab.log && return 0
        sleep .075
    done
    echo "No window $1"
    tail -4 {files,editor,terminal,bar}.log 2>/dev/null || :
    tail -6 lab.log
    return 1
}
echo "BEGIN $name $width $mode"; id; cat /metrics/session/memory.limit_in_bytes
meter time
labwc -d >lab.log 2>&1 &
lpid=$!
for ((i=0;i<100;i++)); do
    if [[ -S /run/user/wayland-0 ]] && wayprobe list >/dev/null 2>&1; then break; fi
    sleep .06
done
meter time
if [[ $width == 1920 ]]; then wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz || exit 1; fi
swaybg -c '#17334c' >bg.log 2>&1 &
env LD_PRELOAD=$lib yambar >bar.log 2>&1 &
bar=$!
for ((i=0;i<60;i++)); do wayprobe first && break; sleep .05; done
if ((i==60)); then head -4 bar.log; exit 2; fi
meter time
sleep 1
kill -0 "$bar" || head -4 bar.log
meter desktop list
./files >files.log 2>&1 &
wait_for "$fm" || { tail -10 files.log; exit 2; }
if [[ $name == files ]]; then
    for ((i=0;i<45;i++)); do wayprobe files && break; sleep .05; done
    if ((i==45)); then echo 'No selection highlight'; exit 2; fi
fi
meter time
sleep .5
meter files list
meter time
./editor >editor.log 2>&1 &
wait_for "$ed" || { tail -10 editor.log; exit 2; }
meter time
sleep 1
meter editor list
if command -v wlrctl >/dev/null; then wlrctl toplevel list; fi
for f in bar bg files editor; do echo "$f"; head -3 "$f.log"; done
wayprobe shot "desk$width.ppm"
if [[ $mode == quick ]]; then exit 0; fi
if [[ $mode == pilot ]]; then
    swayimg /Sample.jpg >img.log 2>&1 &
    sleep 1.5
    wayprobe shot viewer.ppm
    head -6 img.log
    meter image list
    exit 0
fi
if [[ $mode == panel ]]; then
    wayprobe click 145 19
else
    ./terminal >terminal.log 2>&1 &
fi
wait_for Terminal || exit 2
sleep .6
meter work list
wayprobe click "$((ex+150))" "$((y+140))"
if [[ $mode == panel ]]; then
    wayprobe key ctrl+Home
    wayprobe key x
    wayprobe key ctrl+s
    sleep 1
fi
sleep .3
head -c25 Samples/Weekend.txt; echo
meter ticks; sleep 3; meter ticks
tx=${4:-$((ex+210))}; ty=${5:-$((y+12))}
meter ticks
wayprobe drag "$tx" "$ty" 180 60
meter ticks
wayprobe shot dragged.ppm
wayprobe scroll "$((ex+210))" "$((y+220))" 180 60
wayprobe shot scrolled.ppm
if [[ -f terminal.log ]]; then tail -2 terminal.log; fi
meter finish
EOF
exec dbus-run-session -- bash session "$@"
