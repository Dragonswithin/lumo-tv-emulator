#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Hardware checks require no guest files, QEMU, radio or network.
set -euo pipefail
cd -- "$(dirname "$0")/.."
tmp=$(mktemp -d /var/tmp/lumo-tv.XXXXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
export TMPDIR="$tmp"
ulimit -c 0
if (( !$# )); then
    set -- tests/*.c tests/*.cpp
fi
for file; do
    case "$file" in
        tests/*.cpp) compiler=("${CXX:-c++}" -std=c++11) ;;
        tests/*.c)   compiler=("${CC:-cc}" -std=c17) ;;
        *) echo "Pass test sources under tests/" >&2; exit 2 ;;
    esac
    flags=(-O2 -Wall -Wextra -Werror)
    case "$file" in
        tests/sx7a_panel.c|tests/sx7a_vsync.c|tests/sx7b_flip.c|tests/sx7b_lamp.cpp)
            flags+=(-DLUMO_SX7A_488) ;;
    esac
    "${compiler[@]}" "${flags[@]}" "$file" -o "$tmp/model" -lm
    "$tmp/model"
    printf 'PASS  %s\n' "$file"
done
