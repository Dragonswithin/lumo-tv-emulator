#!/bin/bash
# This run uses precisely the browser-free IceWM package tree before compression.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && ! -e one && ! -e ready && ! -e stop ]]
export S="$E/study" ICE_ONLY=1
bash "$S/guest.sh" >cold-boot.log 2>&1 &
boot=$!
trap 'touch stop; wait "$boot"' EXIT
for ((i=0;i<480;i++)); do
    [[ ! -e ready ]] || break
    kill -0 "$boot" || { tail -10 cold-boot.log; exit 1; }
    sleep .5
done
[[ -e ready ]]
bash "$S/ask.sh" '
    /data/busybox grep " /data " /proc/self/mountinfo
    /data/busybox cat /proc/swaps
    /data/busybox cat /proc/uptime
    /data/cage 610 /start ice 1280 720 fast
' </dev/null >cold
cat cold
touch stop
trap - EXIT
wait "$boot"
