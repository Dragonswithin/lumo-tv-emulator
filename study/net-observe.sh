#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run in project_step after browser-init.sh in the private guest.
# Use 1 for the original 30 starts, or supply the first and last numbers.
# A retry of the tab belongs to the same desktop start.
# Build wpe-build.sh --net-observe and stage /data/net-observe first.
# Each run gets a new desktop. The guest's filesystem cache can stay warm.
#
# Join NETTASK supervisor to worker event=lab-launch code, then use launch
# plus ms for the same guest monotonic clock as at. NETPOLL reports the
# ready set before dispatch. A relay reports connected after /init sends Y,
# which can precede exec. Neither that nor a commit proves WebKit's private
# initialization ACK. Watch EOF and worker EOF refer to lifetime sockets.
# They cannot establish which endpoint first closed the WebKit connection.
# NETGAP measures our observer's wake delay. A sample can miss a short task.
set -euo pipefail
study=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -f ready && ! -e stop ]]
[[ ( $# == 1 || $# == 2 ) && $1 =~ ^[1-9][0-9]{0,2}$ && ${2:-30} =~ ^[1-9][0-9]{0,2}$ ]]
end=${2:-30}
(( $1 <= end && end <= 150 ))
result=0
failure=0
for ((i=$1; i<=end; ++i)); do
    if [[ -e hold || -e stop ]]; then break; fi
    echo "NETRUN start=$i primary=0 secondary=1"
    status=0
    bash "$study/ask.sh" '/data/net-observe && cd /data/desktop/home/Home &&
        /data/busybox grep -qx "both tabs ready and closed" browser-check &&
        /data/busybox grep -q "^paint=0 1 ready " browser-log &&
        /data/busybox grep -q "^paint=1 1 ready " browser-log &&
        ! /data/busybox grep -Eq "^paint=[01] 1 (failed|full)|^broker-lost " browser-log' \
        </dev/null || status=$?
    echo "NETRESULT start=$i status=$status"
    if ((status != 0)); then
        result=1
        # Preserve a failed cold launch. Stop on a lost lab connection.
        if ((status == failure || status == 124 || status == 126 || status == 127)) ||
            [[ -e stop ]]; then break; fi
        failure=$status
    fi
done
exit "$result"
