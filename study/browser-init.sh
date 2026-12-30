#!/data/busybox sh
# Via ask.sh in a newly imaged guest before starting any desktop.
set -eu
b=/data/busybox
test "$($b uname -r)" = 3.10.0
test "$($b uname -m)" = armv7l
test -x /data/browse
cd /data/browser-root/desktop
for dir in profile cookies Downloads /data/desktop/home/Home; do
    test -d "$dir" && test ! -L "$dir" && test -z "$($b ls -A "$dir")" || exit 1
done
$b chown 26189:26189 profile
$b chown 26191:26191 cookies
$b chmod 0700 profile cookies
$b chown 26189:7349 Downloads
$b chmod 2770 Downloads
cd /data/desktop/home/Home
$b chown 7349:7349 .
$b chmod 0700 .
$b mkdir Downloads
$b chown 7349:7349 Downloads
$b chmod 0700 Downloads
