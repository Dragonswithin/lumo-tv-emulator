#!/bin/bash
# Run inside the disposable guest as uid 1001. Files and home are generated.
set -u
name=$1 w=$2 h=$3 mode=$4
export DISPLAY=:1 XDG_CONFIG_HOME=$HOME/.config XDG_CACHE_HOME=$HOME/.cache
export GDK_BACKEND=x11 NO_AT_BRIDGE=1 XDG_DATA_DIRS=/usr/local/share:/usr/share
export FB=/tmp/fb/Xvfb_screen0 SHELL=/bin/bash
export GTK_THEME=Adwaita LANG=C.UTF-8
mkdir -p Templates
mkdir -p /tmp/fb "$XDG_CONFIG_HOME"/{gtk-3.0,xfce4/xfconf/xfce-perchannel-xml} "$XDG_CACHE_HOME" .icewm
echo -e '[Settings]\ngtk-icon-theme-name=Adwaita\ngtk-font-name=DejaVu Sans 12\ngtk-enable-animations=false' > .config/gtk-3.0/settings.ini
echo 'Theme="CrystalBlue/default.theme"' > .icewm/theme
printf '%s\n' 'ShowTaskBar=1' 'TaskBarShowCPUStatus=0' 'TaskBarShowNetStatus=0' 'TaskBarShowMailboxStatus=0' 'TaskBarShowAPMStatus=0' 'TaskBarShowWindows=1' 'TimeFormat="%H:%M"' 'WorkspaceNames="1","2"' 'TitleFontNameXft="DejaVu Sans:size=12:bold"' 'TaskBarShowWorkspaces=1' > .icewm/preferences
echo -e 'prog Files folder xfe\nprog Editor edit xfw\nprog Terminal xterm xterm' > .icewm/menu
if [[ $name == xfce ]]; then
    export XDG_CURRENT_DESKTOP=XFCE
    conf=.config/xfce4/xfconf/xfce-perchannel-xml
    if [[ -f /etc/xdg/xfce4/panel/default.xml ]]; then
        cp /etc/xdg/xfce4/panel/default.xml "$conf/xfce4-panel.xml"
    fi
fi
mkdir -p Samples/{Documents,Pictures,Music,Archive,Projects}
printf '%s\n' 'Weekend in the hills' '====================' '' 'Saturday' '  08:30   Meet at the station' '  10:00   Ridge trail' '  12:30   Picnic at the lake' '' 'Sunday' '  09:00   Farmers market' '  11:30   Train home' '' 'To bring' '  Water, lunch, camera, walking shoes' '' 'Trail notes' '-----------' > Samples/Weekend.txt
for ((i=1;i<=900;i++)); do printf '%03d  Mile %04d  |  %s  |  elevation %03d m\n' "$i" "$((i*3))" 'Creek and woodland' "$((i*13%520))"; done >> Samples/Weekend.txt
echo -e 'Stop,Time\nStation,08:30\nLake,12:30' >Samples/Timetable.csv
echo 'Pine ridge, south path and lake.' >Samples/Route.txt
echo 'Morning light / North shore' >Samples/Photos.txt
echo 'Lake loop' >Samples/Archive/Lake.txt
echo 'Station path' >Samples/Archive/Station.txt
echo 'Spring trip' >Samples/Archive/Spring.txt
loader=$(find /usr/bin /usr/lib -name gdk-pixbuf-query-loaders |head -1)
if [[ -n $loader ]]; then
    export GDK_PIXBUF_MODULE_FILE=$HOME/pixbuf
    "$loader" >pixbuf
fi
echo "BEGIN $name ${w}x$h $mode"
id; cat /{mnt,metrics}/session/memory.limit_in_bytes 2>/dev/null
meter time
Xvfb :1 -screen 0 "${w}x${h}x24" -fbdir /tmp/fb -nolisten tcp -noreset -extension GLX >xvfb.log 2>&1 &
xp=$!
tries=75
[[ -d /mnt/session ]] && tries=700
for ((i=0;i<tries;i++)); do
    damage ready 2>/dev/null && break
    if ! kill -0 "$xp"; then head -12 xvfb.log; exit 1; fi
    sleep .08
done
if ((i == tries)); then
    meter time
    head -20 xvfb.log
    echo "Xvfb did not accept a connection"
    exit 1
fi
meter time
# Include session bus startup in the launch interval.
apps=/apps
if [[ -f /usr/local/bin/apps ]]; then apps=/usr/local/bin/apps; fi
exec dbus-run-session -- /bin/bash "$apps" "$@"
