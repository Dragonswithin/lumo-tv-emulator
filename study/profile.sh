#!/bin/bash
# Labwc, LXQt components on the Wayland platform, no X application or sound.
set -u
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-0 QT_QPA_PLATFORM=wayland
export XDG_CURRENT_DESKTOP=LXQt:labwc LXQT_PANEL_PLUGINS_DIR=/usr/lib/lxqt-panel TZ="${TZ:-UTC}" QT_QPA_PLATFORMTHEME=lxqt QT_QUICK_BACKEND=software
export XDG_MENU_PREFIX=lxqt- QT_STYLE_OVERRIDE=Fusion XDG_SESSION_DESKTOP=lxqt
export COLORTERM=truecolor
export SHELL=/bin/bash XDG_CONFIG_HOME="$HOME/.config" XDG_CACHE_HOME="$HOME/.cache"
export NO_AT_BRIDGE=1 PULSE_SERVER=unix:/run/user/no-audio PS1='sample $ '
unset DISPLAY LD_PRELOAD
export USER=Home LOGNAME=Home HOME=/home/Home XDG_CONFIG_HOME=/home/Home/.config XDG_CACHE_HOME=/home/Home/.cache
cd "$HOME" || exit 1

# What Desktop settings saved, read here: asking the program would load Qt
# before the desktop starts. Anything but its one exact line gives the defaults.
# Diagnostic visits can pin the resolution without changing the saved setting.
prefs='1280 400 3'
pref_file=.config/lumo-desktop.conf
pref_format='^(1280|1920) ([2-7][0-9]{2}|800) ([1-9]|1[0-2])$'
if [[ -f $pref_file && ! -L $pref_file ]]; then
    read -r -n 32 line <"$pref_file" && [[ $line =~ $pref_format ]] && prefs=$line
fi
read -r desktop_width double_ms wheel_lines <<<"$prefs"
if [[ $1 != auto ]]; then desktop_width=$1; fi

mkdir -p .config/{labwc,lxqt,pcmanfm-qt/lxqt,qterminal.org} .cache Desktop
echo 'XDG_DESKTOP_DIR="$HOME/Desktop"' >.config/user-dirs.dirs
if [[ ! -e .config/mimeapps.list ]]; then
    cat >.config/mimeapps.list <<'EOF'
[Default Applications]
text/plain=cc.cubocore.CorePad.desktop;
image/png=lximage-qt.desktop;
image/jpeg=lximage-qt.desktop;
inode/directory=pcmanfm-qt.desktop;
EOF
fi
mkdir -p .config/cubocore
cat >.config/cubocore/coreapps.conf <<'EOF'
[CorePad]
Font=@Variant(\0\0\0@\0\0\0\x12\0m\0o\0n\0o\0s\0p\0\x61\0\x63\0\x65@\x2c\0\0\0\0\0\0\xff\xff\xff\xff\x5\x1\0\x32\x10)
WindowMaximized=false
WindowSize=@Size(610 500)
EOF
cat >.config/qterminal.org/qterminal.ini <<'EOF'
[General]
fontFamily=DejaVu Sans Mono
fontSize=12
colorScheme=Linux
showMenu=false
AlwaysShowTabs=false
HideTabBarWithOneTab=true
EOF
# Fusion draws a check box's outline as a darker shade of the window, which is
# invisible on these colours. No palette entry changes that, so programs get
# this sheet by their -stylesheet argument. Not the desktop's file manager: it
# ends at once with one, and it also serves the Files windows.
cat >.config/lumo-check.svg <<'EOF'
<svg width="16" height="16" xmlns="http://www.w3.org/2000/svg">
 <path fill="none" stroke="#7be6c3" stroke-width="2.5" d="M3 8.5l3.5 3.5L13 4.5"/>
</svg>
EOF
cat >.config/lumo.qss <<'EOF'
QCheckBox::indicator, QRadioButton::indicator, QGroupBox::indicator, QAbstractItemView::indicator {
    width: 16px; height: 16px; border: 2px solid #a9c4da; background: #132537;
}
QRadioButton::indicator { border-radius: 10px; }
QCheckBox::indicator:disabled, QRadioButton::indicator:disabled,
QGroupBox::indicator:disabled { border-color: #6d879d; }
QCheckBox::indicator:checked, QGroupBox::indicator:checked,
QAbstractItemView::indicator:checked { image: url(/home/Home/.config/lumo-check.svg); }
QRadioButton::indicator:checked { background: #7be6c3; }
EOF
cat >.config/lxqt/lxqt.conf <<EOF
[General]
__userfile__=true
icon_theme=breeze-dark
theme=system
single_click_activate=false
[Qt]
doubleClickInterval=$double_ms
wheelScrollLines=$wheel_lines
font="DejaVu Sans,14,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"
style=Fusion
[Palette]
base_color=#132537
window_color=#20364a
window_text_color=#ebf5ff
text_color=#ebf5ff
highlight_color=#7be6c3
highlighted_text_color=#102333
link_color=#66dbde
link_visited_color=#a4ccee
tooltip_base_color=#0e1d2d
tooltip_text_color=#f4f8ff
EOF
# A literal en space after the time gives the same inset as Start (~10 px
# at 14 pt). Keep it inside Qt date-format quotes so it survives trimming.
# Open and save dialogs of the programs: the same places as in Files.
cat >.config/lxqt/filedialog.conf <<'EOF'
[Places]
HiddenPlaces=menu://applications/, network:///, computer:///
EOF
cat >.config/lxqt/panel.conf <<'EOF'
[General]
preferred_backend=LXQt:wlroots, labwc:wlroots
panels=panel1
[panel1]
plugins=start,taskbar,worldclock
position=Bottom
height=48
panelSize=48
iconSize=32
desktop=0
[start]
type=customcommand
command=echo Start
repeat=false
click=/usr/local/bin/desktop-settings --menu
text=" %1 "
alignment=Left
[taskbar]
type=taskbar
buttonWidth=224
closeOnMiddleClick=true
groupingEnabled=false
[worldclock]
type=worldclock
useAdvancedManualFormat=true
customFormat=ddd d MMM    HH:mm' '
alignment=Right
[showdesktop]
alignment=Right
type=showdesktop
EOF
cat >.config/pcmanfm-qt/lxqt/settings.conf <<'EOF'
[System]
IconThemeName=breeze-dark
FallbackIconThemeName=breeze-dark
Terminal=qterminal
[Behavior]
SingleClick=false
ConfirmDelete=true
UseTrash=false
[Desktop]
DesktopShortcuts=Home
WallpaperMode=stretch
Wallpaper=/home/Home/.config/wall.svg
BgColor=#122c43
FgColor=#ffffff
ShadowColor=#000000
Font="DejaVu Sans,14,-1,5,400,0,0,0,0,0"
[Places]
HiddenPlaces=menu://applications/, network:///, computer:///
[Volume]
MountOnStartup=false
MountRemovable=false
AutoRun=false
[FolderView]
Mode=icon
BigIconSize=54
SidePaneIconSize=22
[Window]
LastWindowHeight=504
LastWindowWidth=790
RememberWindowSize=true
SplitterPos=140
[Thumbnail]
ShowThumbnails=false
EOF
cat >.config/labwc/rc.xml <<EOF
<labwc_config>
 <core><xwaylandPersistence>no</xwaylandPersistence></core>
 <mouse><doubleClickTime>$double_ms</doubleClickTime></mouse>
 <theme><name>Lumo</name><titlebar><layout>:iconify,max,close</layout></titlebar><font><name>DejaVu Sans</name><size>14</size></font></theme>
 <keyboard><default/><keybind key="Super_L" onRelease="yes"><action name="Execute" command="/usr/local/bin/desktop-settings --menu"/></keybind></keyboard>
 <windowRules>
   <windowRule identifier="lumo-start" skipTaskbar="yes"><action name="MoveTo" x="0" y="356"/></windowRule>
   <windowRule identifier="lumo-start-full" skipTaskbar="yes"><action name="MoveTo" x="0" y="300"/></windowRule>
   <windowRule type="normal" identifier="pcmanfm-qt"><action name="ResizeTo" width="500" height="420"/><action name="MoveTo" x="140" y="45"/></windowRule>
   <windowRule type="normal" identifier="cc.cubocore.CorePad"><action name="ResizeTo" width="565" height="510"/><action name="MoveTo" x="654" y="63"/></windowRule>
   <windowRule type="normal" identifier="qterminal"><action name="ResizeTo" width="1040" height="625"/><action name="MoveTo" x="120" y="5"/></windowRule>
 </windowRules>
</labwc_config>
EOF
mkdir -p .config/menus .local/share/applications
mkdir -p .local/share/themes/Lumo/labwc
for pair in close:close max:maximize max_toggled:restore iconify:minimize; do
    for state in active inactive; do
        ln -sf "/usr/share/icons/breeze-dark/actions/22/window-${pair#*:}.svg" ".local/share/themes/Lumo/labwc/${pair%:*}-$state.svg"
    done
done
cat >.config/wall.svg <<'EOF'
<svg width="1920" height="1080" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="bay" x2=".93" y2=".47">
   <stop stop-color="#184e5b"/><stop offset=".52" stop-color="#102c49"/><stop offset="1" stop-color="#081a30"/>
  </linearGradient>
  <linearGradient id="tide" x2=".4" y2="1">
   <stop stop-color="#56d9bf" stop-opacity=".29"/><stop offset="1" stop-color="#0b1b38" stop-opacity="0"/>
  </linearGradient>
 </defs>
 <path fill="url(#bay)" d="M0 0h1920v1080H0z"/>
 <path fill="url(#tide)" d="M0 663C550 978 940 205 1920 430V1080H0Z"/>
 <path opacity=".36" fill="url(#tide)" d="M0 854C770 1010 1250 611 1920 820V1080H0Z"/>
</svg>
EOF
cat >.config/labwc/themerc-override <<'EOF'
border.width: 2
window.active.border.color: #71e4c2
window.inactive.border.color: #34516a
window.active.title.bg.color: #132e40
window.inactive.title.bg.color: #122437
window.active.label.text.color: #8bf4d3
window.inactive.label.text.color: #d3e2ef
window.active.button.unpressed.image.color: #90f3d6
window.inactive.button.unpressed.image.color: #c3d5e3
window.button.hover.bg.color: #43818a
window.button.width: 38
window.button.height: 34
window.titlebar.padding.height: 2
menu.items.bg.color: #142b41
menu.items.text.color: #edfaf8
menu.items.active.bg.color: #7ce4be
menu.items.active.text.color: #102433
EOF
entry(){
    cat >".local/share/applications/$1.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=$2
Icon=$3
Exec=$4
Terminal=false
Categories=Utility;
EOF
}
entry pcmanfm-qt Files system-file-manager 'pcmanfm-qt -stylesheet=/home/Home/.config/lumo.qss --profile=lxqt /home/Home'
entry cc.cubocore.CorePad Editor accessories-text-editor 'corepad -stylesheet=/home/Home/.config/lumo.qss'
entry lximage-qt Pictures image-x-generic 'lximage-qt -stylesheet=/home/Home/.config/lumo.qss'
entry qterminal Terminal utilities-terminal 'qterminal -stylesheet=/home/Home/.config/lumo.qss'
entry browser Browser internet-web-browser '/usr/local/bin/bridge-guest --browser'
entry desktop-settings 'Desktop settings' preferences-system '/usr/local/bin/desktop-settings -stylesheet=/home/Home/.config/lumo.qss'
entry return 'Return to Hub' system-shutdown /usr/local/bin/lumo-return
cat >.config/menus/lumo.menu <<'EOF'
<Menu><Name>Applications</Name><AppDir>/home/Home/.local/share/applications</AppDir>
<Include><All/></Include><Layout>
<Filename>pcmanfm-qt.desktop</Filename>
<Filename>cc.cubocore.CorePad.desktop</Filename>
<Filename>lximage-qt.desktop</Filename>
<Filename>qterminal.desktop</Filename>
<Filename>browser.desktop</Filename>
<Filename>desktop-settings.desktop</Filename>
<Separator/><Filename>return.desktop</Filename></Layout></Menu>
EOF
if [[ $desktop_width == 1920 ]]; then
    sed -i -e 's/y="356"/y="534"/' -e 's/size>14/size>20/' -e 's/width="500" height="420"/width="760" height="622"/' -e 's/x="140" y="45"/x="232" y="71"/' -e 's/width="565" height="510"/width="852" height="817"/' -e 's/x="654" y="63"/x="1016" y="90"/' -e 's/width="1040" height="625"/width="1560" height="938"/' -e 's/x="120" y="5"/x="180" y="8"/' .config/labwc/rc.xml
fi

if [[ ${4:-24} == 12 ]]; then
    sed -i 's/HH:mm/h:mm AP/' .config/lxqt/panel.conf
fi
# The study shot deliberately tiles three windows. Start ordinary visits with
# a roomier Files window. Keep the user-selected layout across resolutions.
if [[ -z ${LUMO_TILE_SAMPLE:-} ]]; then
    if [[ $desktop_width == 1920 ]]; then
        sed -i 's/width="760" height="622"/width="1190" height="760"/' .config/labwc/rc.xml
    else
        sed -i 's/width="500" height="420"/width="790" height="500"/' .config/labwc/rc.xml
    fi
fi
export QT_FONT_DPI=96
if [[ $desktop_width == 1920 ]]; then export QT_SCALE_FACTOR=1.5; fi
