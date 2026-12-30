#!/bin/bash
# Qt headers and libstdc++ headers from the verified matching Alpine APKs.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]
cc=$PWD/asys/usr/include/c++/15.2.0
qt=$PWD/asys/usr/include/qt6
lib=$PWD/desktop-extra/root/usr/lib
./cross -O2 -Wall -fPIC -std=c++17 -nostdinc++ -isystem "$cc" -isystem "$cc/armv7-alpine-linux-musleabihf" \
    -isystem "$qt" -isystem "$qt/QtCore" -isystem "$qt/QtGui" -isystem "$qt/QtWidgets" \
    -L"$lib" -L"$PWD/desktop-extra/root/lib" "$E/study/$1.cpp" \
    -o "$1" -l:libQt6Widgets.so.6 -l:libQt6Gui.so.6 -l:libQt6Core.so.6 -l:libstdc++.so.6 -lm
