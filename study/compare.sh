#!/bin/bash
# Boot a fresh private card with the two uncompressed, browser-free sets.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && ! -e one && ! -e ready && ! -e stop ]]
export S="$E/study" COMPARE=1
bash "$S/guest.sh" >cmpboot 2>&1 &
boot=$!
trap 'touch stop; wait "$boot"' EXIT
for ((i=0;i<480;i++)); do
    [[ ! -e ready ]] || break
    kill -0 "$boot" || { tail -10 cmpboot; exit 1; }
    sleep .5
done
[[ -e ready ]]
ask(){ bash "$S/ask.sh" "$1"; }
ask '/data/busybox grep " /data " /proc/self/mountinfo; /data/busybox cat /proc/swaps' </dev/null
result=0
ask '/data/busybox cat /proc/uptime; /data/cage 610 -s files 1280 run' <"$S/waybench.sh" >labcold 2>&1 || result=$?
tail -8 labcold
ask 'CONTROL=1 /data/cage 610 /start ice 1280 720 fast' </dev/null >icecold 2>&1 || result=$?
tail -6 icecold
for p in desktop/home/test/desk1280 control/home/test/ice; do
    file=${p##*/}
    ask "/sbin/cat /data/$p.ppm" </dev/null >"$file.cold.ppm" || { result=1; continue; }
    magick "$file.cold.ppm" -strip PNG24:"$file.cold.png"
done
if [[ ${RETAIN_SESSION:-0} == 1 ]]; then
    echo "$result" >compare.done
    while [[ ! -f stop ]]; do sleep .3; done
fi
touch stop
trap - EXIT
wait "$boot"
exit "$result"
