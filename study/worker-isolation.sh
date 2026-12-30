#!/data/busybox sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Outer disposable ARM guest only. Hold both WEB workers at a fixture
# barrier. Supply their outer PIDs, or omit both for automatic selection.
# Read kernel metadata only. The separate negative control uses two
# disposable readers of a shared scratch inode outside both workers.
set -eu
b=/data/busybox
web=/data/browser-root/lumo-extras/web
fail() { echo "WORKER_ISOLATION rejected $*" >&2; exit 1; }
test "$($b uname -r)" = 3.10.0 && test "$($b uname -m)" = armv7l || fail kernel
test -x /data/browse && test -x "$web/launch" || fail executables

worker() {
    case "$1" in ''|*[!0-9]*) return 1 ;; esac
    test "/proc/$1/exe" -ef "$web/child-bin/WPEWebProcess" &&
        test "/proc/$1/root/init" -ef "$web/launch" &&
        $b grep -Eq '^Uid:[[:space:]]+26190[[:space:]]' "/proc/$1/status" &&
        $b grep -Eq ':memory:/lumo-desktop/browser/tab[01]$' "/proc/$1/cgroup"
}

if test "$#" = 0; then
    for dir in /proc/[0-9]*; do
        if worker "${dir##*/}"; then set -- "$@" "${dir##*/}"; fi
    done
fi
test "$#" = 2 && test "$1" != "$2" && worker "$1" && worker "$2" ||
    fail "expected two supervised WEB workers, found $#"
group() { $b awk -F: '$2=="memory" {print $3}' "/proc/$1/cgroup"; }
test "$(group "$1")" = "$(group "$2")" || fail different-tabs

namespaces() {
    $b stat -Lc 'NS %n %i' "$1/ns/pid" "$1/ns/ipc" "$1/ns/net" "$1/ns/mnt" || fail namespace
}

snapshot() {
    p=/proc/$1
    echo WEB
    namespaces "$p"
    $b cat "$p/status" "$p/mountinfo" || fail metadata
    # Linux 3.10 lacks NSpid. Inspect the sandbox proc mount directly.
    set -- "$p/root/proc"/[0-9]*
    test "$#" = 2 || fail "visible process count $#"
    echo "VISIBLE $# ${1##*/} ${2##*/}"
    # 3.10 represents namespace handles on each proc superblock. The
    # outer and inner proc mounts have different device numbers even for
    # the same namespace. Compare its kernel-assigned ID across mounts.
    outer=$($b stat -Lc %i "$p/ns/pid") || fail outer-id
    inner=$($b stat -Lc %i "$p/root/proc/2/ns/pid") || fail inner-id
    test -n "$outer" && test "$outer" = "$inner" || fail pid-namespace
    for name in null zero random urandom; do
        test -c "$p/root/dev/$name" || fail "device type $name"
        test "$p/root/dev/$name" -ef "/dev/$name" || fail "device identity $name"
    done
    # Match open regular files by device and inode, including unlinked
    # files. The last digit of fdinfo flags holds the access mode.
    for f in "$p"/fd/[0-9]*; do
        test -e "$f" || fail "descriptor changed ${f##*/}"
        test -f "$f" || continue
        describe "$p" "${f##*/}" FILE
    done
    # Include shared memory mappings even if the worker closed its file
    # descriptor. Keep only device, inode and permissions in the snapshot.
    $b awk '$5 ~ /^[1-9]/ {print "MAPPED", $4, $5, $2; ok=1}
        END {exit !ok}' "$p/maps" || fail mappings
}

describe() {
    id=$($b stat -Lc '%d:%i' "$1/fd/$2") || fail "descriptor stat $2"
    $b awk -v id="$id" -v tag="$3" '/^flags:/ && $2 ~ /^[0-7]+$/ {
        split(id,d,":")
        major=int(d[1]/256)%4096
        minor=d[1]%256+int(d[1]/1048576)*256
        print tag, sprintf("%02x:%02x:%s",major,minor,d[2]), $2; ok=1
    } END {exit !ok}' "$1/fdinfo/$2" || fail "descriptor flags $2"
}

# Deliberately hold the same writable regular file in two helper processes.
# Feed their real fdinfo to the same checker that examined the WEB pair.
control() {
    shared=$($b mktemp /data/descriptor-check.XXXXXX) || fail control
    trap '"$b" rm -f "$shared"' EXIT
    exec 9<>"$shared"
    "$b" rm "$shared" || fail unlink
    trap - EXIT
    # Two distinct child processes inherit descriptor 9. /proc/self in
    # stat and awk refers to the reader itself.
    describe /proc/self 9 CONTROL1
    describe /proc/self 9 CONTROL2
    exec 9>&-
}

# Do not lose collection errors in a pipeline.
rows=$(set -e; namespaces /proc/self; snapshot "$1"; snapshot "$2"; control) || fail snapshot
worker "$1" && worker "$2" || fail "worker changed during snapshot"
printf '%s\n' "$rows" | $b awk '
function fail(reason) { print "WORKER_ISOLATION rejected",reason; exit 1 }
function check(    i,j,k,f) {
    for (i=1; i<=2; i++) {
        for (k in required)
            if (v[i,k] != required[k]) return k
        for (j=1; j<=6; j++) {
            k=private[j]
            if (!v[i,k] || v[1,k]==v[2,k]) return k
            if (j<=4 && (!v[0,k] || v[i,k]==v[0,k])) return k
        }
        for (j=1; j<=2; j++)
            if (v[i,"/tmp"]==v[j,"/dev/shm"]) return "tmpfs"
        if (v[i,"extra"]) return "mount"
    }
    for (f in writable) if (openfile[1,f] && openfile[2,f]) return "descriptor"
    return ""
}
function reject(k,bad,    old,reason) {
    old=v[2,k]; v[2,k]=bad
    reason=check()
    v[2,k]=old
    if (!reason) fail("missed control " k)
}
BEGIN {
    i=0
    split("pid ipc net mnt /tmp /dev/shm",private)
    n=split("Uid: Gid: Groups: CapInh: CapPrm: CapEff: Seccomp: VISIBLE / /proc /usr/lib /usr/share /fonts.conf /init /worker",r)
    for (j=1; j<=n; j++) required[r[j]]=1
}
$1=="WEB" { i++; next }
$1=="NS" { sub(/^.*\//,"",$2); v[i,$2]=$3; next }
$1=="VISIBLE" { v[i,$1]=(NF==4 && $2==2 && $3==1 && $4==2); next }
$1=="MAPPED" {
    key=$2 ":" $3
    openfile[i,key]=1
    if ($4 ~ /^.w.s$/) writable[key]=1
    next
}
$1=="FILE" {
    openfile[i,$2]=1
    if ($3 !~ /[04]$/) writable[$2]=1
    next
}
$1~/^CONTROL[12]$/ { alias[substr($1,8)]= $2; flags[substr($1,8)]=$3; next }
/^(Uid|Gid):/ { v[i,$1]=(NF==5 && $2==26190 && $3==26190 && $4==26190 && $5==26190) }
/^Groups:/ { v[i,$1]=(NF==1) }
/^Cap(Inh|Prm|Eff):/ { v[i,$1]=(NF==2 && $2 ~ /^0+$/) }
/^Seccomp:/ { v[i,$1]=(NF==2 && $2==2) }
/^[0-9]+ / {
    # mountinfo fields 3, 5 and 6 are device, target and per-mount flags.
    path=$5
    if (++seen[i,path]!=1) v[i,"extra"]=1
    if (path=="/tmp" || path=="/dev/shm") {
        if ($4=="/" && $6 ~ /^rw(,|$)/ && $(NF-2)=="tmpfs") v[i,path]=$3
    } else if (path ~ /^\/dev\/(null|zero|u?random)$/) next
    else if ($6 !~ /^ro(,|$)/) v[i,"extra"]=1
    else if (path in required) v[i,path]=1
}
END {
    if (i!=2) fail("count")
    result=check()
    if (result) fail(result)
    # Substitute one fault at a time into the observed, passing pair.
    for (k in required) reject(k,0)
    for (j=1; j<=6; j++) reject(private[j],v[1,private[j]])
    reject("/tmp",v[1,"/dev/shm"])
    reject("extra",1)
    if (!alias[1] || alias[1]!=alias[2]) fail("missing control")
    for (j=1; j<=2; j++) {
        openfile[j,alias[j]]=1
        if (flags[j] !~ /[04]$/) writable[alias[j]]=1
    }
    if (check()!="descriptor") fail("missed shared descriptor")
    print "WORKER_ISOLATION pass=yes shared-writable-control=rejected"
}'
