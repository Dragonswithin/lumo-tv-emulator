#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run in a prepared project_step with E pointing to the emulator checkout.
# Stage relay-idle-old and relay-idle-new in /data in the disposable guest.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
work=$(mktemp -d "$PWD/idle.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
net=$work/bridge/src/network
mkdir -p "$net" "$work/bridge/examples"
cp "$E"/bridge/{Cargo.toml,Cargo.lock} "$work/bridge/"
cp "$E/bridge/examples/relay_idle.rs" "$work/bridge/examples/"
# The example imports pump.rs directly. Leave the rest of the bridge out.
: >"$work/bridge/src/lib.rs"

build_idle() {
    local target=$work/target-$1 bin=$work/relay-idle-$1
    E=$work CARGO_TARGET_DIR=$target bash "$E/study/bridgebuild.sh" --locked --example relay_idle
    install -m755 "$target/armv7-alpine-linux-musleabihf/release/examples/relay_idle" "$bin"
    patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
        --set-rpath /data/desktop/lib:/data/desktop/usr/lib "$bin"
}

cp "$E/bridge/src/network/pump.rs" "$net/"
build_idle new
git -C "$E" show d8b1c33:bridge/src/network/pump.rs >"$net/old.rs"
cat >"$net/pump.rs" <<'RS'
#[path = "old.rs"]
mod old;
use std::os::fd::{AsFd, BorrowedFd};
use std::sync::atomic::AtomicBool;
use std::time::Duration;

pub(super) fn pump(left: impl AsFd, right: impl AsFd, _: BorrowedFd<'_>,
                   idle: Option<Duration>) -> std::io::Result<()> {
    static CANCELLED: AtomicBool = AtomicBool::new(false);
    old::pump(left, right, &CANCELLED, idle.unwrap())
}
RS
build_idle old
mv "$work"/relay-idle-{old,new} .
