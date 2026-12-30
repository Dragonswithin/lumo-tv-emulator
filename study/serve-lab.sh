#!/bin/bash
# Disposable ARM guest peer, isolated from the desktop except for loopback
# and two fresh public files. Its entire PID namespace dies with this script.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=C.UTF-8 LC_ALL=C.UTF-8
umask 077
mode=$1
case $mode in ssh|tmux|mosh) ;; *) exit 2 ;; esac
[[ $(uname -m) == armv7* && $(uname -r) == 3.10* ]]

# Forced command. Never evaluate the command sent by a client. One separate
# authenticated read-only connection relays the fixture's fixed markers.
if [[ $EUID == 7350 && $UID == 7350 && $2 == peer ]]; then
    cd /run/user
    export XDG_RUNTIME_DIR=/run/user
    case "$mode:$SSH_ORIGINAL_COMMAND" in
        *:status)
            for ((i=0;i<200;i++)); do
                if [[ -f echo.status && ! -L echo.status ]]; then
                    exec tail -n +1 -f echo.status
                fi
                sleep .1
            done ;;
        ssh:open) exec term-echo ;;
        tmux:open) exec tmux -S /run/user/mux new-session -s lab /usr/local/bin/term-echo ;;
        tmux:attach) exec tmux -S /run/user/mux attach-session -d -t lab ;;
        mosh:mosh-server\ *|mosh:--\ mosh-server\ *)
            exec mosh-server new -i 127.0.0.1 -c 256 -- /usr/local/bin/term-echo ;;
    esac
    exit 2
fi

[[ $EUID == 0 && $UID == 0 && $# == 1 && -d /exchange ]]
trap 'echo "FAIL $mode"' ERR
exec 2>/dev/null
awk -F: 'NR>2 {gsub(/ /,"",$1); if ($1=="lo") lo=1; else if($1!="sit0") bad=1}
    END{exit !lo||bad}' /proc/net/dev
awk 'NR>1 && $1!="lo"{exit 1}' /proc/net/route
mkdir -p /run/sshd /run/user
chmod 755 /run/sshd
chmod 700 /run/user
chown 7350:7350 /run/user
mkdir /run/peer
cd /run/peer
ssh-keygen -q -t ed25519 -N '' -C sample -f host
# Root-owned and readable by Home only through sshd's local key lookup.
{ printf 'restrict,pty '; term-echo --receive; } >/run/authorized
chmod 644 /run/authorized
cat >config <<EOF
AddressFamily inet
ListenAddress 127.0.0.1
Port 42371
PidFile /run/peer/sshd.pid
HostKey /run/peer/host
AuthorizedKeysFile /run/authorized
AllowUsers Home
PermitRootLogin no
AuthenticationMethods publickey
PasswordAuthentication no
KbdInteractiveAuthentication no
DisableForwarding yes
PermitUserRC no
StrictModes yes
ForceCommand /bin/bash /usr/local/bin/serve-lab.sh $mode peer
EOF
listening() {
    awk '$2=="0100007F:A583" && $4=="0A" {found=1} END{exit !found}' /proc/net/tcp
}
if listening; then echo "FAIL $mode"; exit 1; fi
/usr/sbin/sshd -D -f /run/peer/config </dev/null >/dev/null &
daemon=$!
for ((i=0;i<100;i++)); do
    kill -0 "$daemon"
    if listening; then break; fi
    sleep .05
done
listening
cut -d' ' -f1,2 host.pub | term-echo --publish
echo "PASS $mode"
wait "$daemon"
