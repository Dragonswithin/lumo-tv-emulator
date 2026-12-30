#!/bin/bash
# QTerminal client in the isolated ARM guest. Only this visit's public keys
# cross the directory boundary. The other root owns sshd, tmux and mosh-server.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=C.UTF-8 LC_ALL=C.UTF-8
umask 077
mode=$1
case $mode in ssh|tmux|mosh|local-tmux) ;; *) exit 2 ;; esac
[[ $EUID == 7349 && $UID == 7349 && $(uname -m) == armv7* && $(uname -r) == 3.10* ]]
[[ $XDG_RUNTIME_DIR == /run/user && -O /run/user && ! -L /run/user && -t 0 && -t 1 ]]
status=/run/user/term-$mode.status
echo starting >"$status"
dir=$(mktemp -d /run/user/terminal.XXXXXXXX)
reader=
finish() {
    local rc=$?
    trap - EXIT HUP INT TERM
    if [[ -n $reader ]]; then
        kill "$reader" 2>/dev/null || :
        wait "$reader" 2>/dev/null || :
    fi
    rm -rf -- "$dir"
    echo "$rc" >"$status"
    exit "$rc"
}
trap finish EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
exec 2>/dev/null
unset SSH_AUTH_SOCK SSH_AGENT_PID SSH_ASKPASS SSH_CONNECTION SSH_CLIENT TMUX
if [[ $mode == local-tmux ]]; then
    echo ready >"$status"
    tmux -S "$dir/tmux" new-session /usr/local/bin/term-echo
    exit
fi
# A dormant sit0 tunnel is present in a fresh 3.10 namespace.
awk -F: 'NR>2 {gsub(/ /,"",$1); if ($1=="lo") lo=1; else if($1!="sit0") bad=1}
    END{exit !lo||bad}' /proc/net/dev
awk 'NR>1 && $1!="lo"{exit 1}' /proc/net/route
ssh-keygen -q -t ed25519 -N '' -C sample -f "$dir/client"
cut -d' ' -f1,2 "$dir/client.pub" | term-echo --publish
{ printf '[127.0.0.1]:42371 '; term-echo --receive; } >"$dir/known_hosts"
cat >"$dir/client.conf" <<EOF
Host 127.0.0.1
    User Home
    AddressFamily inet
    Port 42371
    IdentitiesOnly yes
    IdentityFile $dir/client
    IdentityAgent none
    BatchMode yes
    ConnectTimeout 8
    StrictHostKeyChecking yes
    UpdateHostKeys no
    UserKnownHostsFile $dir/known_hosts
    GlobalKnownHostsFile /dev/null
EOF
client=(/usr/bin/ssh -F "$dir/client.conf")
"${client[@]}" -nT 127.0.0.1 status >/run/user/echo.status &
reader=$!
echo ready >"$status"
case $mode in
    ssh) "${client[@]}" -tt 127.0.0.1 open ;;
    tmux)
        # QTerminal sends Return and OpenSSH's local ~. disconnect escape.
        rc=0
        "${client[@]}" -tt -e '~' 127.0.0.1 open || rc=$?
        [[ $rc == 255 ]]
        echo dropped >"$status"
        "${client[@]}" -tt 127.0.0.1 attach ;;
    mosh)
        mosh -4 --experimental-remote-ip=local --ssh="/usr/bin/ssh -F $dir/client.conf" \
            --bind-server=ssh 127.0.0.1 /usr/local/bin/term-echo ;;
esac
