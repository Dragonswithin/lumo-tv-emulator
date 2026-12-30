# In the guest, for image-guest.sh "open": sh -s NAME. Installs the image
# /data/images/NAME as lumo-tv's desktop extra, empties the file cache, opens
# it with lumo-tv's "visit ... walk" and adds the processor time of all cores
# (10 ms ticks) to the lines for the first picture and the settled desktop.
# The image goes back to /data/images afterwards; Home stays for the next one.
set -eu
b=/data/busybox
name=$1
f=/data/lumo-extras/desktop
$b mkdir -p $f
$b chmod 755 /data/lumo-extras
$b chmod 700 $f
bytes=$($b stat -c %s /data/images/$name)
sum=$($b sha256sum /data/images/$name)
sum=${sum%% *}
$b mv /data/images/$name $f/$sum.squashfs
$b chmod 644 $f/$sum.squashfs
$b printf 'interface 1\nbytes %s\nsha256 %s\n' $bytes $sum >$f/installed
$b chmod 644 $f/installed
cpu() {
    read -r _ u n s _ _ q sq _ </proc/stat
    echo $(((u + n + s + q + sq) * 10))
}
$b sync
echo 3 >/proc/sys/vm/drop_caches
$b rm -f /data/visit.log
: >/data/visit.log
start=$(cpu)
/data/visit /data/lumo-desktop walk /data/picture.ppm >/data/visit.log 2>&1 &
visit=$!
# Note the processor time when each line appears; give up after about 150 s.
seen=0
ticks=0
while :; do
    alive=1
    kill -0 $visit 2>/dev/null || alive=0
    n=0
    while read -r line; do
        n=$((n + 1))
        [ $n -le $seen ] && continue
        case $line in
            first* | settled*) echo "$name: $line, cpu_ms=$(($(cpu) - start))" ;;
            *) echo "$name: $line" ;;
        esac
    done </data/visit.log
    seen=$n
    [ $alive = 1 ] || break
    ticks=$((ticks + 1))
    [ $ticks -lt 600 ] || { echo "$name: gave up"; kill $visit; break; }
    $b sleep .25
done
$b mv $f/$sum.squashfs /data/images/$name
