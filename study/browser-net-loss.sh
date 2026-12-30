#!/data/busybox sh
# Only in the disposable ARM guest after staging --net-loss-fixture.
set -eu
b=/data/busybox
test "$($b uname -r)" = 3.10.0
test "$($b uname -m)" = armv7l
cd /data/browser-root/desktop
for marker in cookies/before-one cookies/before-two Downloads/arm-after Downloads/after-paint; do
    test ! -e "$marker" && test ! -L "$marker" || exit 1
done
run() {
    result=$(/data/browse /data/browser-root /data/desktop "--net-$1" 2>&1) || {
        printf '%s\n' "$result"
        exit 1
    }
    printf '%s\n' "$result"
    count() {
        printf '%s\n' "$result" | "$b" grep -c "$1" || :
    }
    test "$(count '^tab=0 reason=net-lost$')" = "$2"
    test "$(count '^retry tab=0 generation=1 reason=net-before-frame$')" = "$3"
    test "$(count '^tab=0 generation=1 DEAD$')" = "$4"
    test "$(count '^tab=0 generation=1 NLOS$')" = 1
    test "$(count 'role=net event=refused code=82$')" -ge "$3"
    echo "$1 passed"
}
set -C
: >cookies/before-one
run before 1 1 0
: >Downloads/arm-after
run after 1 0 1
: >cookies/before-one
: >cookies/before-two
run twice 2 1 1
