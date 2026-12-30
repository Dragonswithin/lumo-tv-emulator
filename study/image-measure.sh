#!/data/busybox sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs inside the guest of image-guest.sh, after browser-init.sh.
# First tries the image mounted read-only as the desktop root, as a TV would
# hold it. Then starts the unpacked desktop with "browse --measure" and prints
# one sample per line: seconds since the start, memory in use (MemTotal less
# MemFree, Buffers and Cached, KiB), the desktop group's charge and the first
# tab's group below it (bytes, with the programs' cached file pages).
# "ready" is the session's own marker; "tab" is the first painted page.
set -u
b=/data/busybox
up() { $b cut -d' ' -f1 /proc/uptime; }
used() {
    $b awk '/^MemTotal:/{t=$2} /^MemFree:/{f=$2} /^Buffers:/{u=$2} /^Cached:/{c=$2}
        END{print t-f-u-c}' /proc/meminfo
}

# The 3.10 kernel's loop devices sit in /dev/block, as for study/cage.c.
loop=/dev/block/loop2
mounted() { $b losetup -r $loop /data/desktop.squashfs && $b mount -t squashfs -o ro $loop "$1"; }
unmounted() {
    $b umount "$1"
    $b losetup -d $loop
}
$b mkdir -p /data/sq
if mounted /data/sq; then
    echo "squashfs mounted files=$($b find /data/sq -type f | $b wc -l)"
    unmounted /data/sq
    $b mv /data/desktop /data/desktop.dir
    $b mkdir /data/desktop
    mounted /data/desktop
    /data/browse /data/browser-root /data/desktop --measure >/data/mounted.out 2>&1
    echo "mounted-root exit=$?"
    $b tail -n 3 /data/mounted.out
    unmounted /data/desktop
    $b rmdir /data/desktop
    $b mv /data/desktop.dir /data/desktop
else
    echo "squashfs mount failed"
fi

$b sync
echo 3 >/proc/sys/vm/drop_caches
$b awk '/^MemTotal:/{print "total_kib=" $2}' /proc/meminfo
echo "base used=$(used)"
start=$(up)
/data/browse /data/browser-root /data/desktop --measure >/data/measure.out 2>&1 &
owner=$!
group= ready= tab=
since() { $b awk -v a="$start" -v b="$(up)" 'BEGIN{printf "%.1f", b-a}'; }
while kill -0 $owner 2>/dev/null; do
    if [ -z "$ready" ]; then
        for p in /proc/[0-9]*; do
            [ -e $p/root/run/user/lumo-ready ] || continue
            ready=$(since)
            echo "ready t=$ready"
            break
        done
        [ -n "$ready" ] || { $b sleep 0.2; continue; }
        for f in /proc/$owner/fd/* /proc/[0-9]*/fd/*; do
            [ -e $f/lumo-desktop/memory.usage_in_bytes ] || continue
            group=$f/lumo-desktop
            break
        done
        [ -z "$group" ] || echo "use_hierarchy=$($b cat $group/memory.use_hierarchy)"
    fi
    if [ -z "$tab" ] && $b grep -qs '^paint=0 1 ready' /proc/[0-9]*/root/home/Home/browser-log; then
        tab=$(since)
        echo "tab t=$tab"
    fi
    charge=0 page=0
    [ -z "$group" ] || charge=$($b cat $group/memory.usage_in_bytes 2>/dev/null)
    [ -z "$group" ] || page=$($b cat $group/browser/tab0/memory.usage_in_bytes 2>/dev/null)
    echo "sample t=$(since) used=$(used) group=$charge tab0=${page:-0}"
    $b sleep 1
done
wait $owner
echo "measure exit=$?"
$b tail -n 2 /data/measure.out
