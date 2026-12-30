#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Unprivileged child of cage.c in a disposable private ARM network namespace.
# Example guest command after chown 7349:7349 /data/desktop/https-lab/leaf.key
#   TERMLAB=1 /data/cage 610 /https-lab/run.sh --utc HOST_EPOCH [COMMAND ...]
# If supplied, COMMAND runs after all controls, with only the origin and CA
# path exported. It must explicitly opt into this fixture CA for that visit.
set -euo pipefail
umask 077
export LC_ALL=C
fail() { printf '%s\n' "$*" >&2; exit 1; }
[[ $UID == "$EUID" && ($UID == 7349 || $UID == 1001) && $(uname -m) == armv7* && $(uname -r) == 3.10* ]]
[[ ${XDG_RUNTIME_DIR:-} == /run/user && -O /run/user && ! -L /run/user ]]
[[ ${1:-} == --utc && ${2:-} =~ ^[1-9][0-9]{9}$ ]] || fail 'Pass --utc with the current host UTC epoch'
host=$2
shift 2
guest=$(date -u +%s)
printf 'host_utc=%s guest_utc=%s delta_s=%d\n' "$host" "$guest" "$((guest-host))"
(( guest >= host-120 && guest <= host+120 )) || fail 'Guest UTC differs from host by over 120 s'
# Linux 3.10 creates a dormant sit0 tunnel even in a new network namespace.
interfaces=$(ip link | awk -F': ' '/^[0-9]+:/ && /[<,]UP[,>]/ {print $2}')
[[ $interfaces == lo ]] || fail 'Expected only loopback in this namespace'
lab=/https-lab
[[ -O $lab/leaf.key && ! -L $lab/leaf.key && $(stat -c %a "$lab/leaf.key") == 600 ]] ||
    fail 'Guest needs the leaf key owned by its own uid and mode 0600'
[[ -x /usr/bin/openssl && -d $lab/www ]] || fail 'Missing Alpine openssl or pages'
unset http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY SSL_CERT_DIR SSL_CERT_FILE
tmp=$(mktemp -d /run/user/https.XXXXXXXX)
server=
cleanup() {
    local rc=$?
    trap - EXIT INT TERM HUP
    if [[ -n $server ]]; then
        kill "$server" 2>/dev/null || :
        wait "$server" 2>/dev/null || :
    fi
    if (( rc )); then
        if [[ -s $tmp/client.log ]]; then tail -6 "$tmp/client.log" >&2; fi
        if [[ -s $tmp/server.log ]]; then tail -6 "$tmp/server.log" >&2; fi
    fi
    rm -rf -- "$tmp"
    exit "$rc"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
listen=127.0.0.1:8443
(
    cd "$lab/www"
    exec /usr/bin/openssl s_server -4 -accept "$listen" -quiet -WWW \
        -cert "$lab/leaf.pem" -key "$lab/leaf.key" -no-CAfile -no-CApath -no-CAstore
) </dev/null >"$tmp/server.log" 2>&1 &
server=$!
for ((i=0; i<160; ++i)); do
    kill -0 "$server" || fail 'TLS server stopped'
    grep -Eq '0100007F:20FB[[:space:]]+00000000:0000[[:space:]]+0A' /proc/net/tcp && break
    sleep .05
done
(( i<160 )) || fail 'TLS server did not bind 127.0.0.1:8443'
client=(timeout 20 /usr/bin/openssl s_client -4 -connect "$listen" -quiet -noservername
        -verify_return_error -no-CApath -no-CAstore)
get() {
    local path=$1
    shift
    printf 'GET /%s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n' "$path" "$listen" |
        "${client[@]}" "$@" >"$tmp/result" 2>"$tmp/client.log"
}
if get plain/index.html -no-CAfile -verify_ip 127.0.0.1; then
    fail 'Unknown CA was accepted'
fi
grep -Eq 'verify error:num=20:|unable to get local issuer certificate' "$tmp/client.log" ||
    fail 'Expected issuer rejection'
echo 'TLS rejected an unknown issuer'
if get plain/index.html -CAfile "$lab/ca.pem" -verify_hostname wrong.invalid; then
    fail 'Wrong hostname was accepted'
fi
grep -Eq 'verify error:num=62:|hostname mismatch' "$tmp/client.log" ||
    fail 'Expected name rejection'
echo 'TLS rejected a mismatched name'
for path in plain/index.html medium/index.html heavy/index.html heavy/hill00.png; do
    get "$path" -CAfile "$lab/ca.pem" -verify_ip 127.0.0.1
    grep -qi '^HTTP/1\.[01] 200 ' "$tmp/result" || fail "Missing HTTP 200 for $path"
    start=$(awk '{n+=length($0)+1} $0=="\r"||$0=="" {print n+1;exit}' "$tmp/result")
    [[ $start =~ ^[0-9]+$ ]] || fail 'No HTTP header terminator'
    tail -c "+$start" "$tmp/result" | cmp - "$lab/www/$path"
    echo "TLS verified 127.0.0.1 and exact response bytes for $path"
done
if (( $# )); then
    export LUMO_TEST_HTTPS_ORIGIN="https://$listen" LUMO_TEST_HTTPS_CA="$lab/ca.pem"
    "$@"
fi
