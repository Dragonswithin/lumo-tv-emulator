#!/data/busybox sh
# Disposable ARM guest only. Start a single tab and hold a second WEB for
# the read-only namespace check. No desktop settings or network changes.
set -eu
b=/data/busybox
test "$($b uname -r)" = 3.10.0
test "$($b uname -m)" = armv7l
cd /data
donefile=browser-root/desktop/Downloads/isolation-done
test ! -e "$donefile" && test ! -L "$donefile" || exit 1
home=desktop/home/Home
test -x worker-isolation.sh && test -x browse
"$b" rm -f "$home/browser-check"
/data/browse /data/browser-root /data/desktop --https </dev/null &
owner=$!
finish() {
    trap - EXIT
    (set -C; : >"$donefile")
    rc=0
    wait "$owner" || rc=$?
    "$b" rm -f "$donefile"
    test "$rc" -eq 0 && "$b" grep -q '^Inspected spare took over' "$home/browser-check"
}
trap finish EXIT
step=0
while ! "$b" grep -qs '^Holding one active and one prewarmed WEB' "$home/browser-check"; do
    kill -0 "$owner"
    step=$((step + 1))
    test "$step" -lt 600 || exit 1
    "$b" sleep .1
done
echo "WORKER_ISOLATION barrier reached"
"$b" sh /data/worker-isolation.sh
