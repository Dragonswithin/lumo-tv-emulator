#!/bin/bash
# Client side of the isolated transport example. Arguments 1920 MODE smoke.
set -eu
[[ $EUID != 0 && $1 == 1920 && $XDG_RUNTIME_DIR == /run/user && -O /run/user ]]
case "$2" in ssh|tmux|mosh|local-tmux) ;; *) exit 2 ;; esac
umask 077
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin
source /usr/local/bin/lumo-profile
# Keep the 14 pt mono font from the desktop profile. This single-line
# fixture does not need any changes to multiline paste confirmation.
printf '%s\n' 'DisableBracketedPasteMode=false' >>.config/qterminal.org/qterminal.ini
# Start windowed to make the second pty size observable across the transport.
sed -i -e '/identifier="qterminal"/c\
 <windowRule identifier="qterminal"><action name="ResizeTo" width="1440" height="810"/><action name="MoveTo" x="100" y="60"/></windowRule>' \
 -e '/<\/labwc_config>/i\
 <keyboard><keybind key="F9"><action name="ToggleMaximize"/></keybind></keyboard>' .config/labwc/rc.xml

cat >/run/user/term-run <<'EOF'
set -eu
mode=$1
scope=$2
result=/run/user/echo.status
transport=/run/user/term-$mode.status
failed=0
term=
labwc >/dev/null 2>&1 &
lab=$!
finish() {
    local rc=$?
    if [[ -n $term ]]; then kill "$term" 2>/dev/null || :; fi
    kill "$lab" 2>/dev/null || :
    if [[ $rc == 0 ]]; then echo "PASS $mode"; else echo "FAIL $mode"; fi
}
trap finish EXIT
fail() { echo "FAIL $mode $*"; failed=1; }
check() { "$@" || fail "$1 $2"; }
expect() {
    local i
    for ((i=0;i<$2;i++)); do
        if grep -qx "$1" "$result" 2>/dev/null; then echo "PASS $mode $1"; return 0; fi
        if grep -Eq '^[0-9]+$' "$transport" 2>/dev/null; then break; fi
        sleep .1
    done
    fail "$1"
    return 1
}
for ((i=0;i<100;i++)); do
    if [[ -S /run/user/wayland-0 ]] && wayprobe list >/dev/null; then break; fi
    sleep .08
done
wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz
qterminal -e /bin/bash /usr/local/bin/terminal.sh "$mode" >/dev/null 2>&1 &
term=$!
expect ready 300
sleep .35
check wayprobe key k
expect keyboard 50
if [[ $mode == tmux || $mode == mosh ]]; then
    if [[ $mode == tmux ]]; then
        # Drop the SSH client, keeping the server's original tmux pane.
        for key in Return shift+grave period; do wayprobe key "$key"; done
        for ((i=0;i<80;i++)); do
            if grep -qx dropped "$transport"; then break; fi
            sleep .1
        done
        grep -qx dropped "$transport"
        echo 'PASS tmux drop'
        action=reconnect
    else
        echo PAUSE
        read -r -t 15 state
        [[ $state == OPEN ]]
        action=resume
    fi
    # Only the process that received k before the interruption can answer j.
    for ((i=0;i<20;i++)); do
        sleep .35
        if grep -qx continued "$result"; then break; fi
        wayprobe key j
    done
    grep -qx continued "$result"
    echo "PASS $mode $action"
fi
if [[ $mode == ssh ]]; then
    check wayprobe key F9
    sleep .65
    check wayprobe key r
    expect resize 40 || :
    grep '^grid ' "$result" || :
fi
if [[ $mode == ssh && $scope != smoke ]]; then
    if [[ $scope == full ]]; then
        for chord in ctrl+x alt+x shift+j Up; do check wayprobe key "$chord"; done
        sleep .25
        for tag in ctrl alt shift up; do expect "$tag" 3 || :; done
    fi
    check wayprobe key Return
    expect return 25 || :
    check wayprobe key shift+Return
    expect shift-return 25 || :
    check wayprobe copy-sample
    if command -v wl-paste >/dev/null; then
        # This guest has one QTerminal and a brand new clipboard. Compare
        # on the pipe without logging the content or writing it to disk.
        printf '%s' 'LumoCafé' >/run/user/expected
        if (set -o pipefail; timeout 4 wl-paste --no-newline 2>/dev/null | cmp -s - /run/user/expected); then
            echo 'PASS ssh desktop-clipboard-utf8'
        else
            fail desktop-clipboard-utf8
        fi
    else
        echo 'No wl-paste for independent clipboard check'
    fi
    expect bracketed 15 || :
    expect utf8 3 || :
    grep -Ex 'unbracketed-utf8|paste-mismatch|copy-shortcut-forwarded|paste-shortcut-forwarded' "$result" || :
    if [[ $scope == full ]]; then
        check wayprobe key h
        sleep .25
        check wayprobe scroll 1050 500 8 20
        expect wheel 10 || :
        check wayprobe key x
    fi
    check wayprobe key v
fi
if [[ $scope != smoke ]]; then
    sleep .35
    check wayprobe shot /home/Home/tty.ppm
fi
if [[ $mode == ssh && $scope == full ]]; then
    meter terminal list
    check wayprobe echo 0 0 1920 1080 12
    check wayprobe flood 100 140 1500 740 8
    expect flood 55 || :
    grep '^lines ' "$result" || :
fi
check wayprobe key q
for ((i=0;i<100;i++)); do
    if grep -Eq '^[0-9]+$' "$transport"; then break; fi
    sleep .1
done
if grep -qx 0 "$transport"; then echo "PASS $mode exit"; else fail exit; fi
echo "terminal mode=$mode failed=$failed"
exit "$failed"
EOF
exec dbus-run-session -- bash /run/user/term-run "$2" "${3:-full}"
