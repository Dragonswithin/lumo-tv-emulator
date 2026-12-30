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
extra=()
case ${1:-} in
    --dns) extra=(--features dns-fixture) ;;
    --relay|--deny|--many|--many-old|--keep|--keep-old) extra=(--features relay-fixture) ;;
esac
# A replay can switch relay generations in the same private scratch step.
# Replace the generated network module as a unit, including removed files.
[[ ! -L links/bridge/src ]]
rm -rf -- links/bridge/src/network
if [[ ${1:-} == --many-old || ${1:-} == --keep-old ]]; then
    if [[ $1 == --many-old ]]; then
        target=$PWD/links-old-target
        revision=d8b1c33
    else
        # The earlier queued relay already accepts the current grant API.
        target=$PWD/links-keep-old-target
        revision=574cf4d
    fi
    tar -C "$E" --exclude=bridge/src/network -cf - bridge/{Cargo.toml,Cargo.lock,src} |
        tar -xf - -C links
    git --no-replace-objects -C "$E" archive "$revision" -- bridge/src/network | tar -xmf - -C links
else
    cp -R "$E"/bridge/{Cargo.toml,Cargo.lock,src} links/bridge/
fi
if [[ ${1:-} == --many-old ]]; then
    git --no-replace-objects -C "$E" archive b105613 -- bridge/examples/browse/{adapter,netlab,tls}.rs |
        tar -xmf - -C links
    python3 -B "$study/old-many.py" "$TMPDIR/links/bridge/examples/browse/adapter.rs"
else
    cp "$E"/bridge/examples/browse/tls.rs links/bridge/examples/browse/
    if ((${#extra[@]})); then
        cp "$E"/bridge/examples/browse/{netlab,adapter}.rs links/bridge/examples/browse/
    fi
fi
if [[ ${1:-} == --keep-old ]]; then
    git --no-replace-objects -C "$E" archive 574cf4d -- bridge/examples/browse/netlab.rs |
        tar -xmf - -C links
fi
if [[ ${1:-} == --dns ]]; then
    cp "$E"/bridge/examples/browse/{dns_fixture,dns_relay}.rs links/bridge/examples/browse/
fi
sed -i 's/"-WWW"/"-HTTP"/' links/bridge/examples/browse/tls.rs
if ((${#extra[@]})); then
    bash "$study/wpe-build.sh" --links-fixture --relay
elif [[ ${1:-} == --one ]]; then
    bash "$study/wpe-build.sh" --links-fixture --one
else
    bash "$study/wpe-build.sh" --links-fixture
fi
unset LUMO_KEEP_FIXTURE
if [[ ${1:-} == --keep || ${1:-} == --keep-old || ${1:-} == --dns ]]; then
    export LUMO_KEEP_FIXTURE=1
fi
E=$PWD/links CARGO_TARGET_DIR=$target bash "$study/bridgebuild.sh" --example browse "${extra[@]}"
unset LUMO_KEEP_FIXTURE
E=$PWD/links bash "$study/qtbuild.sh" browser-ui

stage=$(mktemp -d "$PWD/links-stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
web=$stage/browser-root/lumo-extras/web
install -Dm755 "$target/armv7-alpine-linux-musleabihf/release/examples/browse" "$stage/browse"
patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
    --set-rpath /data/desktop/lib:/data/desktop/usr/lib "$stage/browse"
install -Dm755 browser-ui "$stage/desktop/usr/local/bin/browser-ui"
install -Dm755 wpe-build/launch "$web/launch"
install -Dm755 wpe-build/net-worker "$web/child-bin/WPENetworkProcess"
install -Dm755 wpe-build/view "$web/foreground/view"
for name in WPEWebProcess WPENetworkProcess; do
    install -Dm755 wpe-build/relay "$web/foreground/usr/lib/arm-linux-gnueabihf/wpe-webkit-2.0/$name"
done
install -Dm755 "$study/worker-isolation.sh" "$stage/worker-isolation.sh"
tar --owner=0 --group=0 -czf - -C "$stage" . | bash "$study/ask.sh" '/data/busybox tar -xzf - -C /data'
bash "$study/browser-links.sh" "$@"
