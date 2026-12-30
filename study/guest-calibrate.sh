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
cc=(clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -mfloat-abi=hard
    --sysroot="$root" --gcc-toolchain="$root/usr" -std=c11 -O2 -Wall -Wextra -Werror)
# Keep the raster math identical, including rounding. Only the explicit
# intrinsics in the NEON object operate on multiple pixels at once.
raster=(-ffp-contract=off -fno-vectorize -fno-slp-vectorize -c "$here/guest-calibrate-raster.c")
"${cc[@]}" -mfpu=vfpv3-d16 "${raster[@]}" -o "$work/scalar.o"
"${cc[@]}" -mfpu=neon -DCALIBRATE_NEON "${raster[@]}" -o "$work/neon.o"
"${cc[@]}" -mfpu=neon -fuse-ld=lld -Wl,--threads=1 -static -s \
    "$here/guest-calibrate.c" "$work/scalar.o" "$work/neon.o" -lm -o "$work/guest-calibrate"
mv -fT "$work/guest-calibrate" guest-calibrate
sha256sum guest-calibrate
