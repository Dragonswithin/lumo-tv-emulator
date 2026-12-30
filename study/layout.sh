#!/bin/bash
set -euo pipefail
cd "$TMPDIR"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
# A single root per distribution contains the union of the trial sets.
root=${1:-aroot}
[[ $root =~ ^[[:alnum:]_-]+$ && -O $root && ! -L $root ]]
cd -P "$root"
[[ $PWD == "$TMPDIR/$root" && -d etc && ! -L etc ]]
for target in passwd group hosts hostname machine-id; do
    [[ ! -L etc/$target ]]
done
mkdir -p home/test metrics var/lib/dbus
printf 'test:x:1001:1001:Sample:/home/test:/bin/bash\nnobody:x:65534:65534::/:/bin/false\n' >etc/passwd
printf 'test:x:1001:\ntty:x:5:\nnogroup:x:65534:\n' >etc/group
echo '127.0.0.1 localhost' >etc/hosts
echo 'sample' >etc/hostname
echo bbbb0000000000000000000000000001 >etc/machine-id
ln -sfn /etc/machine-id var/lib/dbus/machine-id
glib-compile-schemas usr/share/glib-2.0/schemas
gtk-update-icon-cache -fqt usr/share/icons/Adwaita
gtk-update-icon-cache -fqt usr/share/icons/hicolor
XDG_DATA_DIRS=$PWD/usr/share update-mime-database usr/share/mime
find . -type f -perm /6000 -exec chmod a-s {} +
