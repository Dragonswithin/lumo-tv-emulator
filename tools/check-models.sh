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
    # Each entry is one build of the test. Models shared by both boards run
    # once as the SX7B board and once with the M60-D1 profile 488 define.
    case "$file" in
        tests/sx7a_capture.c|tests/sx7a_follow.c|tests/sx7a_panel.c|tests/sx7a_vsync.c) builds=("-DLUMO_SX7A_488") ;;
        tests/sx7_c52.cpp|tests/sx7_controller.cpp|tests/sx7a_media.c|tests/sx7b_flip.c|tests/sx7b_lamp.cpp|tests/sx7b_tiles.c)
            builds=("" "-DLUMO_SX7A_488") ;;
        tests/sx7_model.c) builds=("" "-DLUMO_SX7B_BOARD") ;;
        tests/sx7_mixer.c|tests/sx7a_gpu.c) builds=("-DLUMO_SX7B_DRAW" "-DLUMO_SX7B_DRAW -DLUMO_SX7A_488") ;;
        *) builds=("") ;;
    esac
    for build in "${builds[@]}"; do
        read -ra defines <<< "$build"
        "${compiler[@]}" -O2 -Wall -Wextra -Werror "${defines[@]}" "$file" -o "$tmp/model" -lm
        "$tmp/model"
        printf 'PASS  %s%s\n' "$file" "${build:+  $build}"
    done
done
