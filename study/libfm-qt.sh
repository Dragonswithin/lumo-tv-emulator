#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The file manager's library for the desktop image: Alpine's version and source
# of libfm-qt with libfm-qt.patch. Alpine's copy onto an existing file loses
# that file when the disk is full; the patched one copies into a new file and
# renames it over the old one.
# Part of desktop-image.sh: runs under TMPDIR after "image_inputs.py link" and
# "cross.sh wrapper" (for the sysroot's libgcc_s link), takes libfm-qt.lock
# and mesa.lock (X11 headers) inputs and writes $TMPDIR/libfm-qt6.so.
# Host: clang, lld, and moc and uic of the image's Qt.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -x cross ]]
rows() { awk -F'\t' -v k="$1" '$1==k {print $6}' "$S/$2"; }
unpack() { tar -xzf "$1" -C asys --no-same-owner --warning=no-unknown-keyword usr/include "${@:2}"; }

mkdir fmqt-src fmqt-gen fmqt-obj
tar -xf "source/$(basename "$(rows source libfm-qt.lock)")" -C fmqt-src --strip-components=1
patch -d fmqt-src -p1 -s -i "$S/libfm-qt.patch"
# Headers only; the libraries are the image's own. glib keeps one header
# among its libraries.
for path in $(rows rebuild libfm-qt.lock); do
    extra=()
    [[ $path != */glib-dev-* ]] || extra=(usr/lib/glib-2.0/include)
    unpack "alpine/$path" "${extra[@]}"
done
for path in $(rows mesa mesa.lock | grep -E '/(libx11|libxcb|xorgproto)(-dev)?-[0-9]'); do
    [[ $path != *-dev-* && $path != */xorgproto-* ]] || unpack "alpine/$path"
done

# Qt's generators come from the host and have to be the image's Qt.
version=$(awk -F'\t' '$2=="qt6-qtbase" {sub(/-r.*/, "", $3); print $3}' "$S/desktop.lock")
host=/usr/lib/qt6
[[ $("$host/moc" -v) == "moc $version" ]] || { echo "libfm-qt.sh needs Qt $version tools" >&2; exit 1; }
src=fmqt-src/src gen=$PWD/fmqt-gen
# What CMake's generate_export_header would write.
printf '#pragma once\n#define LIBFM_QT_API __attribute__((visibility("default")))\n#define FM_QT6_DEPRECATED __attribute__((deprecated))\n' >"$gen/fm-qt6_export.h"
for ui in "$src"/*.ui; do
    "$host/uic" "$ui" -o "$gen/ui_$(basename "${ui%.ui}").h"
done
grep -l -r --include='*.h' -E '^\s*Q_OBJECT' "$src" | while read -r header; do
    name=${header#"$src/"}
    "$host/moc" -DQT_NO_KEYWORDS "$header" -o "$gen/moc_$(tr / _ <<<"${name%.h}").cpp"
done

root=$PWD/asys usr=$PWD/asys/usr
cc=$usr/include/c++/15.2.0 qt=$usr/include/qt6
flags=(--target=armv7-linux-musleabihf -mcpu=cortex-a9 --sysroot="$root" -O3 -fPIC
    # -w: upstream's code warns about its own old calls. Hidden as CMake builds
    # it: only what libfm-qt exports leaves the library.
    -w -fvisibility=hidden -ffile-prefix-map="$PWD=/build"
    -DNDEBUG -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_USE_QSTRINGBUILDER -DQT_NO_OPENGL
    -DLIBFM_QT_DATA_DIR='"/usr/share/libfm-qt6"' -DGETTEXT_PACKAGE='""'
    -I"$src" -I"$src/core" -I"$src/core/legacy" -I"$gen"
    -isystem "$usr/include/glib-2.0" -isystem "$usr/lib/glib-2.0/include"
    -isystem "$usr/include/gio-unix-2.0" -isystem "$usr/include/menu-cache")
cxx=(-std=c++17 -fvisibility-inlines-hidden -nostdinc++ -isystem "$cc"
    -isystem "$cc/armv7-alpine-linux-musleabihf" -isystem "$qt" -isystem "$qt/QtCore"
    -isystem "$qt/QtGui" -isystem "$qt/QtWidgets" -isystem "$qt/QtCore/$version"
    -isystem "$qt/QtCore/$version/QtCore" -isystem "$qt/QtGui/$version"
    -isystem "$qt/QtGui/$version/QtGui")
# One unit for all of them, as CMake does: private headers lean on the widgets
# that another one brought in.
(cd "$gen" && { echo '#include <QtWidgets>'; printf '#include "%s"\n' moc_*.cpp; } >mocs.cpp)
# The sources that CMake lists, without its tests.
sources=$(sed -n '/^set(libfm_core_SRCS/,/^set(libfm_UIS/p' "$src/CMakeLists.txt" |
    grep -oE '^ *[A-Za-z0-9_/-]+\.(c|cpp)' | tr -d ' ' | sort -u)
pids=()
compile() {
    local obj
    obj=fmqt-obj/$(tr / _ <<<"${1#"$PWD/"}").o
    if [[ $1 == *.c ]]; then
        clang "${flags[@]}" -c "$1" -o "$obj"
    else
        clang++ "${flags[@]}" "${cxx[@]}" -c "$1" -o "$obj"
    fi
}
for source in $(printf "$src/%s\n" $sources) "$gen"/mocs.cpp; do
    compile "$source" &
    pids+=($!)
    if ((${#pids[@]} == 4)); then
        for pid in "${pids[@]}"; do wait "$pid"; done
        pids=()
    fi
done
for pid in "${pids[@]}"; do wait "$pid"; done
# The compiler's start files, which would give this, are not in the sysroot.
echo 'void *__dso_handle __attribute__((visibility("hidden"))) = &__dso_handle;' >fmqt-obj/handle.c
compile "$PWD/fmqt-obj/handle.c"

lib=$PWD/desktop-extra/root/usr/lib
clang++ --target=armv7-linux-musleabihf -mcpu=cortex-a9 --sysroot="$root" -fuse-ld=lld \
    -Wl,--threads=4 -shared -nostdlib -s -Wl,-soname,libfm-qt6.so.17 -Wl,--no-undefined \
    "$usr/lib/crti.o" fmqt-obj/*.o -o libfm-qt6.so -L"$lib" -L"$PWD/desktop-extra/root/lib" \
    -L"$usr/lib" -l:libQt6Widgets.so.6 -l:libQt6Gui.so.6 -l:libQt6Core.so.6 -l:libgio-2.0.so.0 \
    -l:libglib-2.0.so.0 -l:libgobject-2.0.so.0 -l:libmenu-cache.so.3 -l:libxcb.so.1 \
    -l:libexif.so.12 -l:libintl.so.8 -l:libstdc++.so.6 -lm -lc -lgcc_s "$usr/lib/crtn.o"
