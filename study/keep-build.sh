#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
study=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
./cross -std=gnu11 -O2 -Wall -Wextra -Werror "$study/keep-server.c" \
    -o keep-server -lssl -lcrypto -pthread
