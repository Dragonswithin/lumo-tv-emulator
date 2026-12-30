#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Synthetic class registration only. One fresh ARM process per attempt.
set -euo pipefail
s=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -f ready && ! -e stop && ! -e hold ]]
bash "$s/wpe-build.sh" --net-order
[[ ! -e hold ]]
tar --owner=0 --group=0 -cf - -C wpe-build net-order net-order-run |
    bash "$s/ask.sh" '/data/busybox tar -xf - -C /data/browser-root/lumo-extras/web/foreground/usr/lib'
for phase in cold warm; do
    for ((n=1; n<=${1:-20}; n++)); do
        [[ ! -e hold && ! -e stop ]]
        bash "$s/ask.sh" "/data/browser-root/lumo-extras/web/foreground/usr/lib/net-order-run $phase" </dev/null
    done
done
