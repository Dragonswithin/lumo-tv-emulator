#!/data/busybox sh
# SPDX-License-Identifier: GPL-2.0-or-later
# One case per new disposable ARM guest, after browser-init.sh.
set -eu
b=/data/busybox
test "$($b uname -m)" = armv7l && test "$($b uname -r)" = 3.10.0 || exit 2
case "${1:-}" in
    clean|dirty|late) flag=--cache ;;
    anon) flag=--shortage ;;
    *) exit 2 ;;
esac
test -x /data/cache-load
test ! -e /data/cache-lab-now
umask 077
cd /data
( set -C; : >cache-lab-enabled )
load= watch=
done_lab() {
    trap - EXIT
    for pid in "$load" "$watch"; do
        if test -n "$pid"; then
            kill "$pid" 2>/dev/null || :
            wait "$pid" 2>/dev/null || :
        fi
    done
    $b cat cache-lab-log desktop/home/Home/browser-check || :
    $b rm -f cache-lab-enabled cache-lab-now cache-lab-log
}
trap done_lab EXIT
trap 'exit 1' HUP INT TERM
stats() {
    $b awk '/^(Active\(file\)|Inactive\(file\)|Mapped|Dirty|Writeback|MemFree|LowFree|HighFree|Shmem|Unevictable|PageTables|Slab):/ {
        printf "%s%d ",$1,$2 } END { print "" }' /proc/meminfo
}
stats
$b awk '$1=="Node" || $1=="low"' /proc/zoneinfo
/data/cache-load "$1" </dev/null >cache-lab-log &
load=$!
until $b grep -qx primed cache-lab-log; do
    kill -0 "$load"
    $b sleep .1
done
stats
(
    while kill -0 "$load"; do
        stats
        $b sleep .25
    done
) </dev/null &
watch=$!
/data/browse /data/browser-root /data/desktop "$flag" </dev/null
kill -0 "$load"
stats
if $b dmesg | $b grep -E 'Out of memory:|Kill process |Killed process |lowmemorykiller: Killing'; then
    exit 1
fi
echo "pressure case=$1 passed"
