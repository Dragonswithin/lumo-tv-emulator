#!/data/busybox sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs inside the guest of image-guest.sh, after browser-init.sh.
# First tries the image mounted read-only as the desktop root, as a TV would
# hold it. Then starts the unpacked desktop with "browse --measure" and prints
# one sample per line: seconds since the start, memory in use (MemTotal less
# MemFree, Buffers and Cached, KiB) and the desktop group's charge (bytes).
# "ready" is the session's own marker; "tab" is the first painted page.
set -u
b=/data/busybox
up() { $b cut -d' ' -f1 /proc/uptime; }
used() {
    $b awk '/^MemTotal:/{t=$2} /^MemFree:/{f=$2} /^Buffers:/{u=$2} /^Cached:/{c=$2}
        END{print t-f-u-c}' /proc/meminfo
}

$b mkdir -p /data/sq
if $b mount -t squashfs -o loop,ro /data/desktop.squashfs /data/sq; then
    echo "squashfs mounted files=$($b find /data/sq -type f | $b wc -l)"
    $b umount /data/sq
    $b mv /data/desktop /data/desktop.dir
    $b mkdir /data/desktop
    $b mount -t squashfs -o loop,ro /data/desktop.squashfs /data/desktop
    /data/browse /data/browser-root /data/desktop --measure >/data/mounted.out 2>&1
    echo "mounted-root exit=$?"
    $b tail -n 3 /data/mounted.out
    $b umount /data/desktop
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
inside= group= ready= tab=
since() { $b awk -v a="$start" -v b="$(up)" 'BEGIN{printf "%.1f", b-a}'; }
while kill -0 $owner 2>/dev/null; do
    if [ -z "$ready" ]; then
        for p in /proc/[0-9]*; do
            [ -e $p/root/run/user/lumo-ready ] || continue
            inside=$p/root ready=$(since)
            echo "ready t=$ready"
            break
        done
        [ -n "$ready" ] || { $b sleep 0.2; continue; }
        for f in /proc/$owner/fd/* /proc/[0-9]*/fd/*; do
            [ -e $f/lumo-desktop/memory.usage_in_bytes ] || continue
            group=$f/lumo-desktop/memory.usage_in_bytes
            break
        done
    fi
    if [ -z "$tab" ] && $b grep -q '^paint=0 1 ready' $inside/home/Home/browser-log 2>/dev/null; then
        tab=$(since)
        echo "tab t=$tab"
    fi
    echo "sample t=$(since) used=$(used) group=$([ -z "$group" ] || $b cat $group 2>/dev/null)"
    $b sleep 1
done
wait $owner
echo "measure exit=$?"
$b tail -n 2 /data/measure.out
