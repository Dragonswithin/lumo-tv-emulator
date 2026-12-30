#!/data/busybox sh
# Run only via ask.sh in the isolated 4-core guest with synthetic Home.
set -eu
b=/data/busybox
test "$($b uname -r)" = 3.10.0
test "$($b uname -m)" = armv7l
test "$($b grep -c '^processor' /proc/cpuinfo)" = 4
cd /data/desktop/home/Home
test -x /data/browse && test -f /data/browser-root/lumo-extras/web/foreground/view
first= second=
finish() {
    trap - EXIT HUP INT TERM
    for job in "$first" "$second"; do
        if test -n "$job"; then
            kill "$job" 2>/dev/null || :
            wait "$job" 2>/dev/null || :
        fi
    done
}
trap finish EXIT
trap 'exit 1' HUP INT TERM
# Keep two virtual CPUs runnable. Never open a host device or a network.
$b dd if=/dev/zero of=/dev/null bs=16384 >/dev/null 2>&1 &
first=$!
$b dd if=/dev/zero of=/dev/null bs=16384 >/dev/null 2>&1 &
second=$!
stamp() {
    $b awk '{print "guest_uptime_s=" $1}' /proc/uptime
    $b awk '{print "load_task_ticks=" $14 + $15}' "/proc/$first/stat" "/proc/$second/stat"
}
visit() {
    kill -0 "$first" "$second"
    stamp
    rc=0
    /data/browse /data/browser-root /data/desktop "$1" || rc=$?
    $b cat browser-check
    $b grep -v '^rect ' browser-log | $b tail -60
    stamp
    kill -0 "$first" "$second"
    test "$rc" = 0 || exit "$rc"
}
for i in 1 2 3 4 5 6 7 8 9 10; do
    echo "start=$i"
    visit --start
    $b grep -qx 'both tabs ready and closed' browser-check
    for phase in '0 1 ready' '1 1 loading' '1 1 ready'; do
        $b grep -q "^paint=$phase " browser-log
    done
    if $b grep -Eq '^paint=[01] 1 (failed|full)|^broker-lost ' browser-log; then exit 2; fi
    echo "passed=$i"
done
visit --pressure
$b grep -qx 'surviving tab painted a later scroll position' browser-check
$b grep -q '^paint=1 2 full' browser-log
$b grep -q '^paint=1 3 ready' browser-log
if $b grep -q '^paint=1 2 failed' browser-log; then exit 2; fi
echo "ten starts, pressure isolation and reload passed"
