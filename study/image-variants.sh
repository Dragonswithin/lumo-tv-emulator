#!/bin/bash
# Prepare what "image-guest.sh IMAGE open" measures: IMAGE's files packed again
# with other compressors, one copy without the real LLVM (llvm-stub.py), and
# the owner programs of one lumo-tv revision (desktop/build.sh there).
# Under project_step.py: image-variants.sh IMAGE TVREV OUT (an empty folder;
# about 1 GB, the caller removes it). LUMO_TV names the lumo-tv checkout.
set -euo pipefail
umask 022
[[ $# == 3 ]] || { echo "usage: image-variants.sh IMAGE TVREV OUT" >&2; exit 2; }
image=$(realpath -e -- "$1")
rev=$2
out=$(realpath -e -- "$3")
S=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
tv=$(realpath -e -- "${LUMO_TV:-$HOME/Projects/lumo-tv}")
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]

git clone -q --shared --no-checkout "$tv" tv
git -C tv checkout -q --detach "$rev"
LUMO_SOURCES=$tv/sources bash tv/desktop/build.sh arm "$TMPDIR/owner"
cp owner/{lumo-desktop,visit} "$out/"
echo "owner programs of $(git -C tv rev-parse --short HEAD)"

pack() {
    mksquashfs "$1" "$out/$3" -noappend -no-progress -all-root -no-xattrs \
        -comp "$2" -b 128K -processors 8 -mkfs-time 0 -all-time 0 >/dev/null
    echo "$3 $(stat -c %s "$out/$3") bytes"
}
cp "$image" "$out/xz"
echo "xz $(stat -c %s "$out/xz") bytes"
unsquashfs -q -n -no-xattrs -d root "$image" >/dev/null
pack root gzip gzip
pack root lzo lzo
python3 -BI "$S/llvm-stub.py" root >stub.s
clang --target=arm-linux-gnueabihf -shared -nostdlib -fuse-ld=lld \
    -Wl,-soname,libLLVM.so.23.1 -o stub.so stub.s
rm root/usr/lib/libLLVM.so.23.1
install -m755 stub.so root/usr/lib/libLLVM.so.23.1
pack root gzip gzip-nollvm
