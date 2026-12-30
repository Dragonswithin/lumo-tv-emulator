#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Use the same ARM hard-float sysroot as study/wpe-build.sh. Build only.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
root=$PWD/sysroot
[[ -f $root/usr/lib/arm-linux-gnueabihf/libc.a ]]
work=$(mktemp -d "$PWD/calibrate.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
    --sysroot="$root" --gcc-toolchain="$root/usr" -fuse-ld=lld -Wl,--threads=1 \
    -std=c11 -O2 -Wall -Wextra -Werror -static -s \
    "$here/guest-calibrate.c" -o "$work/guest-calibrate"
mv -fT "$work/guest-calibrate" guest-calibrate
sha256sum guest-calibrate
