#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run inside browser study scratch before a fresh guest. Keep the observer
# and the WPE diagnostic switches out of the regular desktop build.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
[[ -d bench-add/browser-root/lumo-extras/web && ! -L bench-add ]]
bash "$here/wpe-build.sh" --net-observe
bash "$here/bridgebuild.sh" --example browse
bash "$here/qtbuild.sh" browser-ui
web=bench-add/browser-root/lumo-extras/web
install -m755 wpe-build/launch "$web/"
install -m755 wpe-build/net-worker "$web/child-bin/WPENetworkProcess"
install -m755 wpe-build/view "$web/foreground/view"
install -m755 wpe-build/net-observe bench-add/
install -m755 "$CARGO_TARGET_DIR/armv7-alpine-linux-musleabihf/release/examples/browse" bench-add/
patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
    --set-rpath /data/desktop/lib:/data/desktop/usr/lib bench-add/browse
install -m755 browser-ui bench-add/desktop/usr/local/bin/
for name in WPEWebProcess WPENetworkProcess; do
    install -m755 wpe-build/relay "$web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/$name"
done
