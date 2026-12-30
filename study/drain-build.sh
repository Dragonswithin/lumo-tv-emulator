#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Control differs only by reverting the timeout calculation to time since FIN.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
work=$(mktemp -d "$PWD/drain.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/bridge"/{src/network,examples}
cp "$E/bridge/"{Cargo.toml,Cargo.lock} "$work/bridge/"
cp "$E/bridge/src/offline.rs" "$work/bridge/src/"
cp "$E/bridge/examples/relay_drain.rs" "$work/bridge/examples/"
: >"$work/bridge/src/lib.rs"
pump=$work/bridge/src/network/pump.rs
for version in current fixed; do
    cp "$E/bridge/src/network/pump.rs" "$pump"
    if [[ $version == fixed ]]; then
        [[ $(grep -Fc 'eof.map(|start| now - start.max(sent))' "$pump") == 1 ]]
        sed -i 's/now - start.max(sent)/now - start/' "$pump"
    fi
    E=$work CARGO_TARGET_DIR=$work/target LUMO_DRAIN_BUILD=$version \
        bash "$E/study/bridgebuild.sh" --locked --example relay_drain
    file=relay-drain-$version
    install -m755 "$work/target/armv7-alpine-linux-musleabihf/release/examples/relay_drain" "$file"
    patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
        --set-rpath /data/desktop/lib:/data/desktop/usr/lib "$file"
done
