#!/bin/bash
# All inputs live in one project_step. No package maintainer scripts or daemons.
set -euo pipefail
# "prepare.sh desktop OUT" builds the desktop product image instead of the lab.
if [[ ${1:-} == desktop ]]; then
    exec bash "$(dirname -- "${BASH_SOURCE[0]}")/desktop-image.sh" "${@:2}"
fi
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
export T=$PWD S="$E/study" D=$PWD/deb
if [[ ! -f deb/verified.tsv ]]; then
    python3 "$S/packages.py" tools ice
fi
extract() {
    mkdir -p "$1"
    local n
    while read -r n; do
        bsdtar xOf "$D/$n.deb" 'data.tar.*' | bsdtar -C "$1" --no-same-owner -xf -
    done
}
if [[ ! -f sysroot/usr/include/stdio.h ]]; then extract sysroot < deb/tools.list; fi
if [[ ! -x desktopfs/usr/bin/Xvfb ]]; then extract desktopfs < <(sort -u deb/ice.list); fi
cd desktopfs
ln -sfn bash bin/sh
ln -sfn /usr/bin/xterm usr/bin/x-terminal-emulator
mkdir -p home/test run dev tmp sys proc metrics var/lib/dbus usr/local/bin
chmod 1777 tmp
printf '%s\n' 'test:x:1001:1001:Sample:/home/test:/bin/bash' 'nobody:x:65534:65534::/:/bin/false' > etc/passwd
printf '%s\n' 'test:x:1001:' 'tty:x:5:' 'nogroup:x:65534:' > etc/group
echo '127.0.0.1 localhost' > etc/hosts
echo 'sample' > etc/hostname
echo bbbb0000000000000000000000000001 > etc/machine-id
ln -sfn /etc/machine-id var/lib/dbus/machine-id
printf '%s\n' 'passwd: files' 'group: files' 'hosts: files' > etc/nsswitch.conf
# Recreate the package data indexes without executing untrusted maintainer scripts.
glib-compile-schemas usr/share/glib-2.0/schemas
XDG_DATA_DIRS=$PWD/usr/share update-mime-database usr/share/mime
gtk-update-icon-cache -fqt usr/share/icons/Adwaita
gtk-update-icon-cache -fqt usr/share/icons/hicolor
chmod -R a+rX .
find . -type f -perm /6000 -exec chmod a-s {} +
