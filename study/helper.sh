#!/bin/bash
# The program inside the desktop image that talks to its owner: lumo-tv's
# bridge-guest at the revision desktop-image.sh pins, built with that project's
# locked Rust library and crates as its desktop/build.sh "helper" does it.
# Unlike there, the flags that name scratch folders go in through a compiler
# wrapper: Cargo hashes RUSTFLAGS into symbol names, and two builds of the
# image would differ. It hashes the scratch path of a sibling crate too, so the
# wrapper also names each crate's "metadata" itself. Part of desktop-image.sh: helper.sh REV, under TMPDIR,
# after desktop-extra/root exists. Writes $TMPDIR/helper-out/bridge-guest.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && $# == 1 ]]
cpu=armv7-unknown-linux-musleabihf
git clone -q --shared --no-checkout "$LUMO_TV" helper
git -C helper checkout -q --detach "$1"
read -r sum _ url < <(grep "rust-std-.*-$cpu" helper/tools/sources.lock)
kit=$LUMO_TV/sources/${url##*/}
[[ $(rustc --version) == "rustc $(cut -d- -f3 <<<"${url##*/}") "* ]] ||
    { echo "lumo-tv's Rust library needs another rustc" >&2; exit 1; }
echo "$sum  $kit" | sha256sum --quiet --strict --check
mkdir helper-arm helper-link helper-cargo
bsdtar -xf "$kit" --strip-components=2 -C helper-arm --include "*/rust-std-$cpu/lib/*"
image=$TMPDIR/desktop-extra/root
ln -s "$image/lib/ld-musl-armhf.so.1" helper-link/libc.so
ln -s "$image/usr/lib/libgcc_s.so.1" helper-link/libgcc_s.so
ln -s "$(realpath -e -- "$image/usr/lib/libxkbcommon.so.0")" helper-link/libxkbcommon.so
printf '%s\n' '[source.crates-io]' 'replace-with = "vendor"' '[source.vendor]' \
    "directory = \"$LUMO_TV/sources/vendor\"" >helper-cargo/config.toml
cat >helper-rustc <<WRAP
#!/bin/bash
[[ " \$* " == *" --target $cpu "* ]] || exec "\$@"
args=() crate= last=
for a; do
    [[ \$last != --crate-name ]] || crate=\$a
    [[ \$a != metadata=* ]] || a=metadata=lumo-\$crate
    args+=("\$a") last=\$a
done
exec "\${args[@]}" --sysroot $TMPDIR/helper-arm -C linker=ld.lld -C linker-flavor=ld.lld \\
    -C link-arg=-zmax-page-size=4096 -C target-feature=-crt-static -C link-self-contained=yes \\
    -L native=$TMPDIR/helper-link -C link-arg=--dynamic-linker=/lib/ld-musl-armhf.so.1 \\
    --remap-path-prefix=$LUMO_TV/sources=/sources --remap-path-prefix=$TMPDIR=/build
WRAP
chmod 755 helper-rustc
RUSTC_WRAPPER=$TMPDIR/helper-rustc CARGO_HOME=$TMPDIR/helper-cargo \
    CARGO_TARGET_DIR=$TMPDIR/helper-target \
    cargo build -j 4 --quiet --locked --offline --manifest-path helper/desktop/Cargo.toml \
    --release --target "$cpu" --bin bridge-guest
install -Dm755 "helper-target/$cpu/release/bridge-guest" helper-out/bridge-guest
