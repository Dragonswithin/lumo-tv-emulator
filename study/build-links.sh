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
target=$PWD/links-target
# A replay can switch relay generations in the same private scratch step.
# Replace the generated network module as a unit, including removed files.
[[ ! -L links/bridge/src ]]
rm -rf -- links/bridge/src/network
if [[ ${1:-} == --many-old ]]; then
    target=$PWD/links-old-target
    tar -C "$E" --exclude=bridge/src/network -cf - bridge/{Cargo.toml,Cargo.lock,src} |
        tar -xf - -C links
    git --no-replace-objects -C "$E" archive d8b1c33 -- bridge/src/network | tar -xmf - -C links
    git --no-replace-objects -C "$E" archive b105613 -- bridge/examples/browse/{adapter,netlab,tls}.rs |
        tar -xmf - -C links
    python3 -B "$study/old-many.py" "$TMPDIR/links/bridge/examples/browse/adapter.rs"
else
    cp -R "$E"/bridge/{Cargo.toml,Cargo.lock,src} links/bridge/
    cp "$E"/bridge/examples/browse/tls.rs links/bridge/examples/browse/
    if [[ ${1:-} == --relay || ${1:-} == --deny || ${1:-} == --many ]]; then
        cp "$E"/bridge/examples/browse/{netlab,adapter}.rs links/bridge/examples/browse/
    fi
fi
sed -i 's/"-WWW"/"-HTTP"/' links/bridge/examples/browse/tls.rs
extra=()
if [[ ${1:-} == --relay || ${1:-} == --deny || ${1:-} == --many || ${1:-} == --many-old ]]; then
    extra=(--features relay-fixture)
    bash "$study/wpe-build.sh" --links-fixture --relay
elif [[ ${1:-} == --one ]]; then
    bash "$study/wpe-build.sh" --links-fixture --one
else
    bash "$study/wpe-build.sh" --links-fixture
fi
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
bash "$study/browser-links.sh" "$@"
