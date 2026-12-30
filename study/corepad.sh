#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# CorePad for the desktop image: Alpine's version and source with corepad.patch,
# which saves through QSaveFile and saves on Ctrl+S (upstream opens "Save As").
# Alpine's program empties the file first and says nothing when the disk is
# full.
# Part of desktop-image.sh: runs under TMPDIR after "image_inputs.py link" and
# "cross.sh wrapper", takes corepad.lock inputs and the Qt headers in asys,
# and writes $TMPDIR/corepad. Host: moc, uic and rcc of the image's Qt.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -x cross ]]
rows() { awk -F'\t' -v k="$1" '$1==k {print $6}' "$S/corepad.lock"; }

mkdir corepad-src corepad-gen
tar -xzf "source/$(basename "$(rows source)")" -C corepad-src --strip-components=1
patch -d corepad-src -p1 -s -i "$S/corepad.patch"
# Headers only; the libraries are the image's own.
tar -xzf "alpine/$(rows corepad)" -C asys --no-same-owner --warning=no-unknown-keyword usr/include

# Qt's generators come from the host and have to be the image's Qt.
version=$(awk -F'\t' '$2=="qt6-qtbase" {sub(/-r.*/, "", $3); print $3}' "$S/desktop.lock")
host=/usr/lib/qt6
[[ $("$host/moc" -v) == "moc $version" ]] || { echo "corepad.sh needs Qt $version tools" >&2; exit 1; }
src=corepad-src/src gen=corepad-gen
"$host/uic" "$src/corepad.ui" -o "$gen/ui_corepad.h"
for header in $(grep -l Q_OBJECT "$src"/*.h); do
    "$host/moc" "$header" -o "$gen/moc_$(basename "${header%.h}").cpp"
done
for name in syntax schemes; do
    "$host/rcc" -name "$name" "corepad-src/$name.qrc" -o "$gen/qrc_$name.cpp"
done

release=$(awk -F'\t' '$2=="corepad" {sub(/-r.*/, "", $3); print $3}' "$S/desktop.lock")
cc=$PWD/asys/usr/include/c++/15.2.0
qt=$PWD/asys/usr/include/qt6
lib=$PWD/desktop-extra/root/usr/lib
# Upstream's build type is Release.
# -w: upstream's code warns about its own old Qt calls.
# Hidden: libcprime has to use its own copies of Qt's inline code. With the
# compiler's copies exported from the program, CorePad crashed at its start.
./cross -w -O3 -DNDEBUG -DQT_NO_DEBUG -fvisibility=hidden -fvisibility-inlines-hidden -DVERSION_TEXT="\"$release\"" -fPIC -std=c++17 -s \
    -ffile-prefix-map="$PWD=/build" -nostdinc++ -isystem "$cc" \
    -isystem "$cc/armv7-alpine-linux-musleabihf" -isystem "$qt" -isystem "$qt/QtCore" \
    -isystem "$qt/QtGui" -isystem "$qt/QtWidgets" -isystem "$qt/QtXml" -I"$src" -I"$gen" \
    "$src"/*.cpp "$gen"/*.cpp -o corepad -L"$lib" -L"$PWD/desktop-extra/root/lib" \
    -l:libcprime-widgets.so.5 -l:libcprime-core.so.5 -l:libQt6Xml.so.6 -l:libQt6Widgets.so.6 \
    -l:libQt6Gui.so.6 -l:libQt6Core.so.6 -l:libstdc++.so.6 -lm
