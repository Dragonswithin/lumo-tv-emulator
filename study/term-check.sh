#!/bin/bash
# Disposable ARM guest only. TERMLAB=1 /data/cage 610 -s 1920 ssh < term-check.sh
set -eu
[[ $EUID != 0 && $1 == 1920 && $XDG_RUNTIME_DIR == /run/user && -O /run/user ]]
case "$2" in ssh|tmux|mosh|local-tmux) ;; *) exit 2 ;; esac
umask 077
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
labwc >/run/user/labwc.log 2>&1 &
lab=$!
finish() {
    if [[ -n $term ]]; then kill "$term" 2>/dev/null || :; fi
    kill "$lab" 2>/dev/null || :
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
qterminal -e /bin/bash /usr/local/bin/terminal.sh "$mode" >/run/user/qterminal.log 2>&1 &
term=$!
if ! expect ready 240; then
    if [[ ! -f $transport ]]; then echo 'QTerminal did not launch terminal.sh'
    elif grep -qx ready "$transport"; then echo 'Transport initialized without fixture'
    elif grep -qx starting "$transport"; then echo 'Transport startup timed out'
    else grep -E '^[0-9]+$' "$transport" | sed 's/^/Transport returned /' || :
    fi
    # Never copy account names, login diagnostics, key material or raw input.
    grep -Eio 'Permission denied|Connection (closed|refused|reset)|Host key verification failed|not found|no such file or directory|server listening|invalid user|account is locked|bad ownership|fatal:|privilege separation|cannot bind|no hostkeys available|bad configuration option|error loading shared library|operation not permitted' \
        "/run/user/term-$mode.log" /run/user/qterminal.log 2>/dev/null | head -16 || :
    exit 1
fi
sleep .35
check wayprobe key k
expect keyboard 15 || :
if [[ $mode == ssh ]]; then
    check wayprobe key F9
    sleep .65
    check wayprobe key r
    expect resize 15 || :
    grep '^grid ' "$result" || :
    if [[ $scope == full ]]; then
        for chord in ctrl+x alt+x shift+j Up; do check wayprobe key "$chord"; done
        sleep .25
        for tag in ctrl alt shift up; do expect "$tag" 3 || :; done
    fi
    check wayprobe key Return
    expect return 10 || :
    check wayprobe key shift+Return
    expect shift-return 10 || :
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
sleep .35
check wayprobe shot /home/Home/tty.ppm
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
