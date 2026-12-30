#!/bin/bash
# Inside the disposable ARM guest, in a QTerminal pty. Run one transport at
# a time. Only the two ephemeral keys created here are used for this visit.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin
export LC_ALL=C.UTF-8 LANG=C.UTF-8
umask 077
mode=${1:-ssh}
case $mode in ssh|tmux|mosh|local-tmux) ;; *) exit 2 ;; esac
[[ $EUID != 0 && $UID == "$EUID" && $(uname -m) == armv7* && $(uname -r) == 3.10* ]]
[[ ${XDG_RUNTIME_DIR:-} == /run/user && -O /run/user && ! -L /run/user ]]
log=/run/user/term-$mode.log
status=/run/user/term-$mode.status
: >"$log"
printf '%s\n' starting >"$status"
dir=$(mktemp -d /run/user/terminal.XXXXXXXX)
server=
finish() {
    local rc=$?
    trap - EXIT HUP INT TERM
    if [[ -n $server ]]; then
        kill "$server" 2>/dev/null || :
        wait "$server" 2>/dev/null || :
    fi
    if [[ -S $dir/tmux ]]; then tmux -S "$dir/tmux" kill-server 2>/dev/null || :; fi
    rm -rf -- "$dir"
    printf '%s\n' "$rc" >"$status"
    exit "$rc"
}
trap finish EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
exec 2>>"$log"
fail() { printf '%s\n' "$*" >&2; exit 1; }
[[ -t 0 && -t 1 ]] || fail 'QTerminal pty required'
[[ -x /usr/local/bin/term-echo ]] || fail 'Missing term-echo fixture'
unset SSH_AUTH_SOCK SSH_AGENT_PID SSH_ASKPASS SSH_CONNECTION SSH_CLIENT TMUX
if [[ $mode == local-tmux ]]; then
    echo ready >"$status"
    tmux -S "$dir/tmux" new-session /usr/local/bin/term-echo
    exit
fi

# Reject a guest with any interface other than this namespace's loopback.
# Linux 3.10 creates a dormant sit0 tunnel even in a new network namespace.
interfaces=$(ip link | awk -F': ' '/^[0-9]+:/ && /[<,]UP[,>]/ {print $2}')
[[ $interfaces == lo ]] || fail 'Expected an isolated loopback namespace'
account=$(id -un)
[[ $account =~ ^[a-zA-Z][a-zA-Z0-9_-]*$ ]] || fail 'Expected a guest account'
port=42371
for key in host client; do
    ssh-keygen -q -t ed25519 -N '' -C "sample-$key" -f "$dir/$key"
done
# Pin the public key before starting the server. No trust-on-first-use.
printf '[localhost]:%s %s\n' "$port" "$(<"$dir/host.pub")" >"$dir/known_hosts"
printf 'restrict,pty %s\n' "$(<"$dir/client.pub")" >"$dir/authorized"
cat >"$dir/server.conf" <<EOF
AddressFamily inet
Port $port
ListenAddress localhost
PidFile $dir/sshd.pid
HostKey $dir/host
AuthorizedKeysFile $dir/authorized
AllowUsers $account
PermitRootLogin no
AuthenticationMethods publickey
PasswordAuthentication no
KbdInteractiveAuthentication no
DisableForwarding yes
StrictModes yes
AcceptEnv LANG LC_ALL
SetEnv PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin XDG_RUNTIME_DIR=/run/user
EOF
cat >"$dir/client.conf" <<EOF
Host *
    User $account
    AddressFamily inet
    Port $port
    IdentitiesOnly yes
    IdentityFile $dir/client
    IdentityAgent none
    BatchMode yes
    ConnectTimeout 8
    StrictHostKeyChecking yes
    UserKnownHostsFile $dir/known_hosts
    GlobalKnownHostsFile $dir/known_hosts
    SendEnv LANG LC_ALL
EOF
ssh -F "$dir/client.conf" -G localhost >"$dir/effective"
grep -Eq '^stricthostkeychecking (true|yes)$' "$dir/effective" ||
    fail 'Host key validation required'
/usr/sbin/sshd -D -e -f "$dir/server.conf" </dev/null >>"$log" 2>&1 &
server=$!
for ((i=0;i<100;i++)); do
    grep -q 'Server listening on' "$log" && break
    kill -0 "$server" || fail 'Loopback sshd stopped'
    sleep .05
done
grep -q 'Server listening on' "$log" || fail 'Loopback sshd did not listen'
echo ready >"$status"
case $mode in
    ssh) ssh -F "$dir/client.conf" -tt localhost /usr/local/bin/term-echo ;;
    tmux) ssh -F "$dir/client.conf" -tt localhost \
        /usr/bin/tmux -S "$dir/tmux" new-session /usr/local/bin/term-echo ;;
    mosh) mosh --ssh="/usr/bin/ssh -F $dir/client.conf" --bind-server=ssh \
        localhost /usr/local/bin/term-echo ;;
esac
