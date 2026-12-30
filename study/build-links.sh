#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Rebuild only the four study components in private project_step scratch.
# Run in a step that already has the verified desktop, WPE and TLS inputs.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . && -f ready && ! -e stop ]]
study=$E/study
python3 -B "$study/browser-links.py" "$@"
mkdir -p links/bridge/examples/browse
cp -R "$E"/bridge/{Cargo.toml,Cargo.lock,src} links/bridge/
sed 's/"-WWW"/"-HTTP"/' "$E/bridge/examples/browse/tls.rs" >links/bridge/examples/browse/tls.rs
extra=()
if [[ ${1:-} == --relay ]]; then
    cp "$E"/bridge/examples/browse/{netlab,adapter}.rs links/bridge/examples/browse/
    extra=(--features relay-fixture)
    bash "$study/wpe-build.sh" --links-fixture --relay
elif [[ ${1:-} == --one ]]; then
    bash "$study/wpe-build.sh" --links-fixture --one
else
    bash "$study/wpe-build.sh" --links-fixture
fi
target=$PWD/links-target
E=$PWD/links CARGO_TARGET_DIR=$target bash "$study/bridgebuild.sh" --example browse "${extra[@]}"
E=$PWD/links bash "$study/qtbuild.sh" browser-ui

stage=$(mktemp -d "$PWD/links-stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
web=$stage/browser-root/lumo-extras/web
install -Dm755 "$target/armv7-alpine-linux-musleabihf/release/examples/browse" "$stage/browse"
patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
    --set-rpath /data/desktop/lib:/data/desktop/usr/lib "$stage/browse"
install -Dm755 browser-ui "$stage/desktop/usr/local/bin/browser-ui"
install -Dm755 wpe-build/launch "$web/launch"
install -Dm755 wpe-build/view "$web/foreground/view"
for name in WPEWebProcess WPENetworkProcess; do
    install -Dm755 wpe-build/relay "$web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/$name"
done
install -Dm755 "$study/worker-isolation.sh" "$stage/worker-isolation.sh"
tar --owner=0 --group=0 -czf - -C "$stage" . | bash "$study/ask.sh" '/data/busybox tar -xzf - -C /data'
bash "$study/browser-links.sh"
