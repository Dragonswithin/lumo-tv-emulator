#!/bin/bash
# Run in a fresh private session. All programs use the Wayland socket directly.
set -u
cat >check <<'EOF'
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
export XDG_SESSION_TYPE=wayland GDK_BACKEND=wayland QT_QPA_PLATFORM=wayland QT_QUICK_BACKEND=software NO_AT_BRIDGE=1
export WAYLAND_DISPLAY=wayland-0 XDG_CURRENT_DESKTOP=labwc
unset DISPLAY
mkdir -p .config/labwc .config/yambar Samples
echo '<labwc_config><core><xwaylandPersistence>no</xwaylandPersistence></core></labwc_config>' >.config/labwc/rc.xml
echo 'Weekend notes' >Samples/Weekend.txt
cat >.config/yambar/config.yml <<'YAML'
bar:
  height: 34
  location: top
  background: 142d41ff
  foreground: ffffffff
  font: DejaVu Sans:size=13
  left:
    - label:
        content: {string: {text: "    Files     Editor     Terminal"}}
  right:
    - clock:
        content: {string: {text: "{time}    "}}
YAML
labwc -d >lab.log 2>&1 &
for ((i=0;i<80;i++)); do test -S /run/user/wayland-0 && break; sleep .1; done
wayprobe list | grep -E 'screencopy|image_copy|keyboard_manager|pointer_manager'
report(){
    wlrctl toplevel list
    meter "$1" list
    grep -iE 'Xwayland|\[map\]' lab.log |tail -9
}
trace(){
    local log=$1 inject=$2
    shift 2
    strace -f -o "$log.calls" -e trace=memfd_create,execve,fcntl64,unlink env LD_PRELOAD="$inject" "$@" >"$log.txt" 2>&1 &
}
lib=/usr/local/bin/shmbuf.so
case "$1" in
stock)
    trace yambar '' yambar
    trace qt '' pcmanfm-qt "$HOME/Samples"
    trace gtk '' thunar "$HOME/Samples"
    trace swayimg '' swayimg /Sample.jpg
    sleep 9
    report ordinary
    wayprobe shot stock.ppm
    ;;
shim)
    trace terminal "$lib" foot -T Terminal /bin/bash -c 'echo "Sample desk"; sleep 120'
    trace gtksh "$lib" thunar "$HOME/Samples"
    trace edit "$lib" mousepad --disable-server "$HOME/Samples/Weekend.txt"
    sleep 8
    report assisted
    wayprobe shot shim.ppm
    ;;
wpe)
    strace -f -o wpe.calls -e trace=memfd_create,execve,open,openat,unlink /wpe/usr/lib/ld-linux-armhf.so.3 --library-path /wpe/usr/lib/arm-linux-gnueabihf /usr/local/bin/wpewindow 8 >wpe.txt 2>&1 &
    wp=$!
    for ((i=0;i<180;i++)); do
        grep -q 'buffer-rendered=1' wpe.txt && break
        kill -0 "$wp" 2>/dev/null || break
        sleep .1
    done
    cat wpe.txt|tail -8
    grep -E '/dev/shm|memfd_create' wpe.calls |tail -6
    report platform
    wayprobe shot wpe.ppm
    exit ;;
esac
for file in *.calls; do
    case "$1:$file" in
        stock:yambar.calls|stock:qt.calls|stock:gtk.calls|stock:swayimg.calls|shim:terminal.calls|shim:gtksh.calls|shim:edit.calls)
        echo "$file"
        tail -4 "${file%.calls}.txt"
        grep -E 'memfd_create|F_ADD_SEALS|F_GET_SEALS|unlink\("/run/user/buffer' "$file" |head -6 ;;
    esac
done
EOF
exec dbus-run-session -- bash check "$1"
