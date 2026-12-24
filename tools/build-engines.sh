#!/usr/bin/env bash
# Build QEMU, uCsim and the optional uplink router privately from pinned local
# archives. Never install on the host.
#
# Usage: build-engines.sh [SOURCES [TARGET [BOARD]]]
#   BOARD m60 (default) is the M60-D1 main board (profile 488): the SX7 model
#   word, the full middle RAM channel and the C52 panel controller.
#   BOARD sx7b is the SX7B comparison board for stock-OS research: the same
#   device models without the profile 488 additions, the SX7B model word
#   (hardware/lumo-model.h) and a 256 MiB middle RAM channel. Its machine
#   option -M lumo-sx7,ram-layout=448|measured selects the staged RAM maps.
set -euo pipefail
umask 077
# SPDX-License-Identifier: GPL-2.0-or-later
project=$(realpath "$(dirname "$0")/..")
lab=$(realpath "${1:-$project/sources}")
target=${2:-"$project/build/engines"}
board=${3:-m60}
case $board in
    m60|sx7b) ;;
    *) echo "Unknown board $board. Expected m60 or sx7b." >&2; exit 1 ;;
esac
qemu=qemu-11.1.4.tar.xz
dtc=dtc-1:1.8.1-1-x86_64.pkg.tar.zst
sdcc=sdcc_4.5.0+dfsg.orig.tar.xz
slirp=libslirp-4.9.8-1-x86_64.pkg.tar.zst
for file in "$qemu" "$dtc" "$sdcc" "$slirp"; do
    if [[ ! -f "$lab/$file" || -L "$lab/$file" ]]; then
        echo "Missing upstream source $file. Use make fetch or supply it locally." >&2
        exit 1
    fi
done
(cd "$lab" && sha256sum --strict --check "$project/tools/engines.sha256")
mkdir -p -- "$(dirname -- "$target")"
# Keep the unpacked SDKs and object files off the project filesystem.
# The only persistent build products are the checked programs and manifest.
parent=$(dirname -- "$target")
if [[ -e $target || -L $target || ! -d $parent ]]; then
    echo "Supply a new build directory inside an existing directory" >&2
    exit 1
fi
publish=
work=$(mktemp -d /var/tmp/lumo-tv.XXXXXXXX)
trap 'rm -rf -- "$work" ${publish:+"$publish"}' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
bwrap --die-with-parent --unshare-all --new-session --clearenv \
    --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib /lib64 --symlink usr/bin /bin \
    --dev /dev --proc /proc --tmpfs /tmp --setenv HOME /tmp --setenv PATH /usr/bin \
    --setenv LC_ALL C --setenv JOBS "${JOBS:-8}" --setenv SOURCE_DATE_EPOCH 1731024000 \
    --setenv PIP_NO_INDEX 1 --setenv PYTHONNOUSERSITE 1 --setenv PYTHONHASHSEED 0 --setenv BOARD "$board" \
    --ro-bind "$project/hardware" /board --ro-bind "$lab/$qemu" /qemu.tar.xz \
    --ro-bind "$lab/$dtc" /dtc.tar.zst --ro-bind "$lab/$sdcc" /sdcc.tar.xz \
    --ro-bind "$project/native" /native --ro-bind "$project/hardware" /hardware \
    --ro-bind "$lab/$slirp" /slirp.tar.zst \
    --bind "$work" /build --chdir /build \
    -- /bin/bash -euo pipefail <<'BUILD'
mkdir dtc slirp obj programs controller
bsdtar -xf /sdcc.tar.xz --no-same-owner --no-same-permissions --strip-components=3 \
    -C controller sdcc-4.5.0+dfsg/sim/ucsim
cd controller
patch --silent -p1 -F0 -f < /board/sx7-8052.patch
cp /board/lumo-{8052,link,ir,ir-keys}.h src/sims/s51.src/
cp /board/lumo-lamp.h src/sims/s51.src/
sed -i '1i#define LUMO_SX7B_DRAW 1' src/sims/s51.src/lumo-8052.h
if [[ $BOARD == m60 ]]; then
    cp /board/lumo-{clock,c52,cec,cec-device,cec-link,cec-wire,ddc,edid,power}.h src/sims/s51.src/
    patch --silent -p1 -F0 -f < /board/sx7a-c52.patch
    sed -i '1i#define LUMO_SX7A_488 1' src/sims/s51.src/lumo-8052.h
fi
sh configure --disable-serio --enable-mcs51-sim CXXFLAGS="-O3 -g0" CFLAGS="-O3 -g0"
make -j"$JOBS" libs
make -j"$JOBS" -C src/sims/s51.src
install -m 500 src/sims/s51.src/ucsim_51 ../programs/
cd ..
bsdtar -xf /dtc.tar.zst --no-same-owner --no-same-permissions -C dtc usr
bsdtar -xf /qemu.tar.xz --no-same-owner --no-same-permissions
cd qemu-11.1.4
patch --silent -p1 -F0 -f < /board/sx7-storage.patch
patch --silent -p1 -F0 -f < /board/sx7-veic.patch
cp /board/lumo.mak configs/devices/arm-softmmu/sx7.mak
cp /board/lumo-sx7.c hw/arm/
cp /board/lumo-media.c hw/mips/
cp /board/lumo-wifi.c hw/usb/
cp /board/lumo-*.h include/hw/misc/
sed -i '1i#define LUMO_SX7B_DRAW 1' include/hw/misc/lumo-{2d,utgard}.h
if [[ $BOARD == m60 ]]; then
    patch --silent -p1 -F0 -f < /board/sx7a-sector.patch
    # The define follows each file's license line.
    sed -i '1a#define LUMO_SX7A_488 1' hw/arm/lumo-sx7.c hw/mips/lumo-media.c
    sed -i '1i#define LUMO_SX7A_488 1' include/hw/misc/lumo-keys.h
else
    sed -i '1a#define LUMO_SX7B_BOARD 1' include/hw/misc/lumo-bus.h
fi
echo CONFIG_USB_HID=y >> configs/devices/arm-softmmu/sx7.mak
for name in sx7b-page sx7b-keys sx7a-clock sx7b-timers sx7a-mixer-irq sx7a-arm-irqs sx7a-usb sx7-execution; do
    patch --silent -p1 -F0 -f < "/board/$name.patch"
done
# sx7-execution.patch goes by line numbers alone, so later changes follow it.
for name in sx7-speed sx7-tlbi sx7-locks sx7-asid sx7-lookup; do
    patch --silent -p1 -F0 -f < "/board/$name.patch"
done
# The WLAN control endpoint needs room for an 8 KiB BCDC response.
sed -i 's/uint8_t data_buf\[4096\]/uint8_t data_buf[8208]/' include/hw/usb/usb.h
sed -i "s/files('dev-hid.c')/files('dev-hid.c', 'lumo-wifi.c')/" hw/usb/meson.build
echo "arm_common_ss.add(when: 'CONFIG_VEXPRESS', if_true: files('lumo-sx7.c'))" >> hw/arm/meson.build
sed -i "/^hw_arch/i mips_ss.add(files('lumo-media.c'))" hw/mips/meson.build
cd ../obj
export LD_LIBRARY_PATH=/build/dtc/usr/lib
../qemu-11.1.4/configure --target-list=arm-softmmu,mipsel-softmmu --with-devices-arm=sx7 \
    --without-default-devices --without-default-features --disable-download --disable-werror \
    --enable-tcg --enable-system --enable-seccomp --enable-pixman --enable-png --enable-fdt=system \
    --disable-debug-info --extra-cflags=-I/build/dtc/usr/include --extra-ldflags=-L/build/dtc/usr/lib
ninja -j"$JOBS" qemu-system-arm qemu-system-mipsel
./qemu-system-arm -machine help | grep '^lumo-sx7 '
./qemu-system-arm -machine help | grep '^lumo-sx7-install '
./qemu-system-mipsel -machine help | grep '^lumo-display '
./qemu-system-mipsel -machine help | grep '^lumo-av '
install -m 500 qemu-system-arm qemu-system-mipsel ../programs/
install -m 400 /build/dtc/usr/lib/libfdt.so.1 ../programs/
cd ..
# The uplink router links against the pinned libslirp, shipped beside it.
bsdtar -xf /slirp.tar.zst --no-same-owner --no-same-permissions -C slirp usr
cc -O2 -std=c17 -Wall -Wextra -Werror -I/build/slirp/usr/include /native/router.c \
    -L/build/slirp/usr/lib -l:libslirp.so.0 -o programs/lumo-router
install -m 400 slirp/usr/lib/libslirp.so.0 programs/
chmod 500 programs/lumo-router
cd programs
sha256sum libfdt.so.1 libslirp.so.0 lumo-router qemu-system-arm qemu-system-mipsel ucsim_51 | tee SHA256SUMS
BUILD
# Verify on the destination filesystem before publishing. An interrupted
# cross-device copy must leave the requested directory available for retry.
publish=$(mktemp -d -- "$parent/.lumo-publish.XXXXXXXX")
mv -- "$work/programs" "$publish/programs"
(cd "$publish/programs" && sha256sum --check --strict --quiet SHA256SUMS)
mv -T -n -- "$publish" "$target"
if [[ -d $publish ]]; then
    echo "Build destination appeared during compilation" >&2
    exit 1
fi
publish=
echo "Built and verified the $board emulation engines."
