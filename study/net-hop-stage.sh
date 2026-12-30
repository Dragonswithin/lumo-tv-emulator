#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Only in a disposable guest already staged with net-stage.sh. No public pages.
set -euo pipefail
study=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -e ready && ! -e stop && ! -e hold ]]
[[ $# == 1 && ( $1 == --net-control || $1 == --net-hops || $1 == --net-observe ||
                 $1 == --net-stacks || $1 == --net-stack-control ) ]]
bash "$study/wpe-build.sh" "$1"
stage=$(mktemp -d "$PWD/hops.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
web=$stage/browser-root/lumo-extras/web
install -Dm755 wpe-build/launch "$web/launch"
install -Dm755 wpe-build/view "$web/foreground/view"
install -Dm755 wpe-build/net-worker "$web/child-bin/WPENetworkProcess"
for name in WPEWebProcess WPENetworkProcess; do
    install -Dm755 wpe-build/relay "$web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/$name"
done
[[ ! -e hold && ! -e stop ]]
tar --owner=0 --group=0 -cf - -C "$stage" . |
    bash "$study/ask.sh" '/data/busybox tar -xf - -C /data'
