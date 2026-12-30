#!/bin/bash
# Use the signed target stdlib matching Alpine's x86_64 rustc.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -f compiler/usr/bin/rustc ]]
cat >acomp <<'EOF'
#!/bin/bash
sys=$TMPDIR/compiler
path="$sys/usr/lib:$sys/lib:$TMPDIR/alpine/x86_64/lib:$TMPDIR/alpine/x86_64/usr/lib"
exec "$sys/lib/ld-musl-x86_64.so.1" --library-path "$path" "$sys/usr/bin/rustc" --sysroot "$sys/usr" "$@"
EOF
cat >alink <<'EOF'
#!/bin/bash
if [[ $0 == *armlink ]]; then
    sys=$TMPDIR/asys
    args=(--target=armv7-linux-musleabihf -mcpu=cortex-a9 -Wl,--dynamic-linker=/lib/ld-musl-armhf.so.1)
else
    sys=$TMPDIR/compiler
    args=(--target=x86_64-linux-musl -Wl,--dynamic-linker="$sys/lib/ld-musl-x86_64.so.1" -Wl,-rpath,"$sys/usr/lib:$sys/lib")
fi
exec clang "${args[@]}" -fuse-ld=lld --sysroot="$sys" -nostdlib -Wl,--threads=3 -L"$sys/usr/lib" -L"$sys/lib" "$sys/usr/lib/Scrt1.o" "$sys/usr/lib/crti.o" "$@" -lc -lgcc_s "$sys/usr/lib/crtn.o"
EOF
chmod 755 acomp alink
ln -sfn alink armlink
ln -sfn libgcc_s.so.1 compiler/usr/lib/libgcc_s.so
export RUSTC=$PWD/acomp CARGO_TARGET_X86_64_ALPINE_LINUX_MUSL_LINKER=$PWD/alink
export CARGO_TARGET_ARMV7_ALPINE_LINUX_MUSLEABIHF_LINKER=$PWD/armlink
export CARGO_TARGET_ARMV7_ALPINE_LINUX_MUSLEABIHF_RUSTFLAGS="-C target-cpu=cortex-a9 -L native=$PWD/asys/usr/lib ${RUSTFLAGS_EXTRA:-}"
cargo build -j 3 --offline --release --target armv7-alpine-linux-musleabihf --manifest-path "$E/bridge/Cargo.toml" "$@"
