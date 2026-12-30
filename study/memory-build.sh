#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run after the Alpine ARM tools are prepared in one private project_step.
# Stage relay-memory-eager and relay-memory-current beside /data/relay-tools.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $PWD == "$(pwd -P)" && -O . ]]
work=$(mktemp -d "$PWD/memory.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$work/bridge"/{src,examples/browse}
cp "$E"/bridge/{Cargo.toml,Cargo.lock} "$work/bridge/"
cp -R "$E"/bridge/src/{network,offline.rs} "$work/bridge/src/"
cp "$E/bridge/examples/relay_memory.rs" "$work/bridge/examples/"
cp "$E/bridge/examples/browse/netlab.rs" "$work/bridge/examples/browse/"
printf 'pub mod network;\n' >"$work/bridge/src/lib.rs"

build_memory() {
    local target=$work/target-$1 bin=$work/relay-memory-$1
    E=$work CARGO_TARGET_DIR=$target LUMO_MEMORY_BUILD=$1 \
        bash "$E/study/bridgebuild.sh" --locked --example relay_memory
    install -m755 "$target/armv7-alpine-linux-musleabihf/release/examples/relay_memory" "$bin"
    rm -rf -- "$target"
    patchelf --set-interpreter /data/desktop/lib/ld-musl-armhf.so.1 \
        --set-rpath /data/desktop/lib:/data/desktop/usr/lib "$bin"
}

build_memory current
# Keep the same queue, deadlines, worker count and copy path. Change only
# the lifetime of the buffer in this scratch copy. Refuse source drift.
python3 -B - "$work/bridge/src/network/pump.rs" <<'PY'
from pathlib import Path
import sys
path = Path(sys.argv[1])
text = path.read_text()
start = "buffer: Box::default(),"
release = "self.buffer = Box::default();"
if text.count(start) != 1 or text.count(release) != 1 or "if self.buffer.is_empty()" not in text:
    raise SystemExit("Unexpected buffer lifetime in pump.rs")
text = text.replace(start, "buffer: vec![0; LIMIT].into_boxed_slice(),")
path.write_text(text.replace(release, ""))
PY
build_memory eager
mv "$work"/relay-memory-{eager,current} .
