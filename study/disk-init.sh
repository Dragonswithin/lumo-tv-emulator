#!/data/busybox sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Via ask.sh, once, before the first "disk" session of image-guest.sh apps:
# moves the unpacked desktop onto an ext4 file system in a file, so that Home
# is on ext4 and can be filled until a user has no byte left, as on the TV.
# The image's own mke2fs makes it, with features that Linux 3.10 can write.
set -eu
b=/data/busybox
old=/data/disk-src/root
$b mkdir -p /data/disk-src
$b mv /data/desktop $old
$b mkdir /data/desktop
size=$(($($b du -sk $old | $b cut -f1) / 1024 + 80))
$b dd if=/dev/zero of=/data/disk.img bs=1M count=0 seek=$size 2>/dev/null
$old/lib/ld-musl-armhf.so.1 --library-path $old/lib:$old/usr/lib $old/sbin/mke2fs -q -m 4 -d $old \
    -O none,has_journal,ext_attr,dir_index,filetype,extent,flex_bg,sparse_super,large_file \
    -t ext4 -b 4096 /data/disk.img
# The guest's /dev has no loop nodes of its own.
test -b /dev/loop7 || $b mknod /dev/loop7 b 7 7
$b losetup /dev/loop7 /data/disk.img
$b mount -t ext4 /dev/loop7 /data/desktop
$b rm -rf /data/disk-src
$b df -k /data/desktop
