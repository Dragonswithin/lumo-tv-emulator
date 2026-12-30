#!/bin/bash
# Mesa for the desktop image without LLVM: the version, source and patches that
# Alpine builds, drawing in software only (softpipe). The desktop never draws
# with it (labwc renders with pixman), but Qt and labwc load these libraries at
# every start, and LLVM behind them cost 2.8 s of a cold start in a guest.
# Part of desktop-image.sh: runs under TMPDIR after "image_inputs.py link",
# takes mesa.lock and build.lock inputs and writes the libraries to
# $TMPDIR/mesa-root/usr/lib under Alpine's names. Host: clang, meson, ninja.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
rows() { awk -F'\t' -v k="$1" '$1==k {print $6}' "$S/$2"; }
unapk() { tar -xzf "$1" -C "$2" --no-same-owner --warning=no-unknown-keyword "${@:3}"; }

# Headers and link files; the image keeps its own runtime libraries.
R=$TMPDIR/msys python=$TMPDIR/mpython
mkdir "$R" "$python" msrc
unapk alpine/alpine-minirootfs-*-armv7.tar.gz "$R"
for path in $(rows alpine build.lock | grep -E '^(main|community)/armv7/' | grep -v '/rust-') \
    $(rows mesa mesa.lock); do
    into=$R
    [[ ${path##*/} != py3-* ]] || into=$python
    unapk "alpine/$path" "$into" --exclude='.[A-Z]*' --exclude='.[a-z]*'
done
tar -xf source/mesa-*.tar.xz -C msrc --strip-components=1
for patch in source/*.patch; do
    patch -d msrc -p1 -s -i "$TMPDIR/$patch"
done

# Start files and libgcc are named by hand: the sysroot has no gcc.
wrapper() {
    local cxx=
    [[ $1 != clang++ ]] || cxx="-nostdinc++ $(printf ' -isystem %s' "$R"/usr/include/c++/*/ \
        "$R"/usr/include/c++/*/armv7-alpine-linux-musleabihf)"
    cat >"$2" <<CC
#!/bin/sh
base="$1 --target=armv7-alpine-linux-musleabihf -mcpu=cortex-a9 --sysroot=$R -fuse-ld=lld -Qunused-arguments $cxx"
start="$R/usr/lib/Scrt1.o -pie"
for a; do
    case \$a in
        -c | -E | -S | -v | -print-* | --print-* | --version | -dumpmachine | -Wl,--version) exec \$base "\$@" ;;
        -shared) start= ;;
    esac
done
exec \$base -nostdlib -L$R/usr/lib -L$R/lib $R/usr/lib/crti.o \$start "\$@" \
    ${cxx:+-lstdc++ -lm} -lc -lgcc_s $R/usr/lib/crtn.o
CC
    chmod 755 "$2"
}
[[ -e $R/usr/lib/libgcc_s.so ]] ||
    ln -s "$(cd "$R/usr/lib" && ls ../../lib/libgcc_s.so.1 libgcc_s.so.1 2>/dev/null | head -1)" "$R/usr/lib/libgcc_s.so"
wrapper clang "$TMPDIR/mcc"
wrapper clang++ "$TMPDIR/mcxx"
cat >mpkg <<PKG
#!/bin/sh
PKG_CONFIG_SYSROOT_DIR=$R PKG_CONFIG_LIBDIR=$R/usr/lib/pkgconfig:$R/usr/share/pkgconfig exec pkg-config "\$@"
PKG
chmod 755 mpkg
cat >mcross <<CROSS
[binaries]
c = '$TMPDIR/mcc'
cpp = '$TMPDIR/mcxx'
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = '$TMPDIR/mpkg'
[built-in options]
c_args = ['-ffile-prefix-map=$TMPDIR=/build']
cpp_args = ['-ffile-prefix-map=$TMPDIR=/build']
[host_machine]
system = 'linux'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'
CROSS

export PYTHONPATH=$(echo "$python"/usr/lib/python3.*/site-packages)
# Alpine's options, less the GPU drivers, Vulkan, video decoding, OpenCL and LLVM.
meson setup mbuild msrc --cross-file mcross --prefix=/usr --libdir=lib --buildtype=plain \
    --wrap-mode=nodownload -Dc_args=-O2 -Dcpp_args=-O2 -Db_ndebug=true -Db_lto=false \
    -Dllvm=disabled -Dgallium-drivers=softpipe -Dvulkan-drivers= -Dvulkan-layers= \
    -Dgallium-va=disabled -Dgallium-rusticl=false -Dvideo-codecs= -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dlmsensors=disabled -Dbuild-tests=false -Dplatforms=x11,wayland \
    -Dgbm=enabled -Dglx=dri -Dopengl=true -Dgles1=enabled -Dgles2=enabled -Degl=enabled \
    -Dexpat=enabled -Dzstd=enabled -Dshader-cache=enabled -Dxmlconfig=enabled \
    -Dallow-kcmp=enabled -Dxlib-lease=enabled
ninja -C mbuild -j8
DESTDIR=$TMPDIR/mesa-root meson install -C mbuild --no-rebuild --strip >/dev/null
