#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the desktop product image from locked inputs: prepare.sh desktop OUT.
#
# Writes OUT/desktop.squashfs and OUT/desktop.receipt. Runs inside one
# project step (all work under TMPDIR) from any checkout of this repository.
# Inputs: build.lock and desktop.lock through the private store
# (image_inputs.py), the ARM NEON engine libraries in that store (built by the
# TV project's web/gpu/tests/wpe-build/build.sh and pinned there), the TV project at
# $LUMO_TV (default: the sibling checkout) and its signed web engine release
# (read only, hash-checked by web.py). No guest, fixture or owner program.
# The network is used only for a locked file that the store does not hold.
# study/README.md, "Desktop image", says what the image expects from outside.
set -euo pipefail
umask 022
started=$SECONDS
[[ $# == 1 ]] || { echo "usage: prepare.sh desktop OUT" >&2; exit 2; }
S=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
E=${S%/study}
out=$(realpath -m -- "$1")
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]] || { echo "Run under project_step.py" >&2; exit 2; }
export E S LUMO_TV=${LUMO_TV:-$E/../lumo-tv}
store=${LUMO_DESKTOP_INPUTS:-$HOME/.local/share/lumo-tv/desktop-inputs}
export LUMO_DESKTOP_INPUTS=$store
for tool in clang lld patchelf bsdtar gpg curl cargo git python3 mksquashfs \
    update-mime-database gtk-update-icon-cache wayland-scanner lrelease6; do
    command -v "$tool" >/dev/null || { echo "Missing host tool: $tool" >&2; exit 1; }
done
[[ -e $LUMO_TV/.git ]] || { echo "No TV project at $LUMO_TV" >&2; exit 1; }
# The engine libraries are the TV project's one build of WebKit for its Web
# Engine and this desktop (web/gpu/tests/wpe-build there, commit abcf5fa).
(cd "$store/neon" && sha256sum --quiet -c "$S/engine.sha256") || {
    echo "Put the engine libraries of study/engine.sha256 into $store/neon" >&2
    exit 1
}
# The helper in the desktop is lumo-tv's bridge-guest, at this revision.
helper_rev=5247688585599250525285d0c89f531003dbaba7
mkdir -p "$out"
[[ ! -e $out/desktop.squashfs ]] || { echo "$out already has an image" >&2; exit 1; }
step() { echo "[$((SECONDS - started)) s] $*"; }

# Background jobs report into their own logs; the first failure stops the build.
pids=() names=()
job() {
    local name=$1
    shift
    ("$@") >"log.$name" 2>&1 &
    pids+=($!) names+=("$name")
}
join() {
    local i failed=0
    for i in "${!pids[@]}"; do
        if ! wait "${pids[i]}"; then
            echo "FAILED ${names[i]}" >&2
            tail -n 25 "log.${names[i]}" >&2
            failed=1
        fi
    done
    pids=() names=()
    ((failed == 0))
}
locked() { awk -F'\t' -v k="$1" '$1==k {print $6}' "$S/build.lock"; }
unapk() { tar -xzf "$1" -C "$2" --no-same-owner --warning=no-unknown-keyword "${@:3}"; }

step "inputs"
python3 -B "$S/image_inputs.py" link

# The desktop's own files, checked and installed by Alpine's apk.
desktop_root() { python3 -B "$S/extra.py" install "$S/desktop.lock"; }
# ARM musl headers and link files for the toolbar and the settings tool.
arm_tools() {
    local path
    mkdir asys
    unapk alpine/alpine-minirootfs-*-armv7.tar.gz asys
    for path in $(locked alpine | grep -E '^(main|community)/armv7/' | grep -v '/rust-'); do
        unapk "alpine/$path" asys --exclude='.[A-Z]*' --exclude='.[a-z]*'
    done
}
# Alpine's x86_64 rustc with its ARM standard library.
rust_tools() {
    local path
    mkdir -p compiler alpine/x86_64
    unapk alpine/alpine-minirootfs-*-x86_64.tar.gz alpine/x86_64
    for path in $(locked alpine | grep '^main/x86_64/'); do
        unapk "alpine/$path" compiler --exclude='.[A-Z]*' --exclude='.[a-z]*'
    done
    for path in $(locked alpine | grep '/armv7/rust-'); do
        unapk "alpine/$path" compiler usr/lib/rustlib
    done
}
# glibc headers and libraries for the launcher and the page view.
sysroot() {
    local path
    mkdir sysroot
    for path in $(locked deb); do
        bsdtar -xOf "deb/${path##*/}" 'data.tar.*' | bsdtar -C sysroot --no-same-owner -xf -
    done
}
engine() { python3 -B "$S/web.py" "$TMPDIR/web-data"; }
crates() {
    CARGO_HOME=$store/cargo cargo fetch --locked --manifest-path "$E/bridge/Cargo.toml"
}

step "extract"
job desktop desktop_root
job arm-tools arm_tools
job rust rust_tools
job sysroot sysroot
job engine engine
job crates crates
join

toolbar() {
    bash "$S/cross.sh" wrapper
    bash "$S/corepad.sh"
    bash "$S/libfm-qt.sh"
    bash "$S/qtbuild.sh" browser-ui
    bash "$S/qtbuild.sh" desktop-settings
}
view() { bash "$S/wpe-build.sh"; }
mesa() { bash "$S/mesa.sh"; }
helper() { bash "$S/helper.sh" "$helper_rev"; }

# The -dev link files point at runtime libraries that only the desktop has.
for name in asys/usr/lib/*.so; do
    [[ -e $name ]] || {
        real=$(readlink "$name")
        [[ ! -e desktop-extra/root/usr/lib/$real ]] ||
            cp -L "desktop-extra/root/usr/lib/$real" "asys/usr/lib/$real"
    }
done

step "build"
job toolbar toolbar
job view view
job mesa mesa
job helper helper
join

step "assemble"
root=$TMPDIR/image
cp -a desktop-extra/root "$root"
# Mesa without LLVM in place of Alpine's, under the same names.
for name in mesa-root/usr/lib/{*.so.*,libgallium-*.so,gbm/dri_gbm.so}; do
    [[ -L $name ]] && continue
    target=$root/usr/lib/${name#mesa-root/usr/lib/}
    [[ -f $target ]] || { echo "Alpine's Mesa has no ${name#mesa-root/}" >&2; exit 1; }
    install -m755 "$name" "$target"
done
rm "$root"/usr/lib/libLLVM* "$root"/usr/lib/libSPIRV-Tools* "$root"/usr/bin/spirv-*
install -m755 browser-ui desktop-settings "$root/usr/local/bin/"
install -m755 helper-out/bridge-guest "$root/usr/local/bin/bridge-guest"
# What a new tab of the browser shows.
install -Dm644 "$S/start.html" "$root/usr/share/lumo-browser/start/assets/index.html"
# CorePad with a save that keeps the old file when the disk is full.
install -m755 corepad "$root/usr/bin/corepad"
# The file manager's library with a copy that keeps the old file, under its name.
[[ -f $root/usr/lib/libfm-qt6.so.17.0.0 ]] || { echo "Alpine's libfm-qt has another version" >&2; exit 1; }
install -m755 libfm-qt6.so "$root/usr/lib/libfm-qt6.so.17.0.0"
# The one sentence that has to say more: deleting is for good, there is no trash.
mkdir -p "$root/usr/share/libfm-qt6/translations"
lrelease6 -silent "$S/delete.ts" -qm "$root/usr/share/libfm-qt6/translations/libfm-qt_C.qm"
web=$root/usr/lib/lumo-web
cp -a web-data/lumo-extras/web "$web"
glibc=foreground/usr/lib/arm-linux-gnueabihf
# The NEON build replaces the release's three scalar engine files.
install -m755 "$store/neon/WPEWebProcess" "$web/child-bin/WPEWebProcess"
install -m644 "$store/neon/libWPEWebKit-2.0.so.1" "$web/$glibc/libWPEWebKit-2.0.so.1"
install -m644 "$store/neon/libWPEInjectedBundle.so" \
    "$web/$glibc/wpe-webkit-2.0/injected-bundle/libWPEInjectedBundle.so"
# The desktop launcher, network process, page view and relays.
install -m755 wpe-build/launch "$web/launch"
install -m755 wpe-build/net-worker "$web/child-bin/WPENetworkProcess"
install -m755 wpe-build/view "$web/foreground/view"
for name in WPEWebProcess WPENetworkProcess; do
    install -m755 wpe-build/relay "$web/$glibc/wpe-webkit-2.0/$name"
done
# Logs and caches carry the build's clock.
rm -rf -- "$root/var/log/apk.log" "$root"/var/cache/apk/* "$root"/var/cache/misc/*
chmod -R u+rwX,go+rX "$root"
chmod 700 "$root/home/Home"

step "pack"
mksquashfs "$root" "$out/desktop.squashfs" -noappend -no-progress -all-root -no-xattrs \
    -comp gzip -b 128K -processors 4 -mkfs-time 0 -all-time 0 >log.pack

# Per-file checksums let two builds be compared without unpacking either image.
(cd "$root" && find . -type f ! -path ./home/Home -print0 | sort -z | xargs -0 sha256sum) >"$out/desktop.files"
{
    echo "image_sha256 $(sha256sum "$out/desktop.squashfs" | cut -d' ' -f1)"
    echo "image_bytes $(stat -c %s "$out/desktop.squashfs")"
    echo "unpacked_bytes $(du -sb "$root" | cut -f1)"
    echo "web_engine_bytes $(du -sb "$web" | cut -f1)"
    echo "files $(wc -l <"$out/desktop.files")"
    echo "build_seconds $((SECONDS - started))"
    echo "repository $(git -C "$E" rev-parse HEAD)$(git -C "$E" diff --quiet HEAD || echo +changes)"
    echo "tv_helper_revision $helper_rev"
    echo "tv_view_revision $(sed -n 's/^rev=//p' "$S/wpe-build.sh")"
    echo "mesa_lock_sha256 $(sha256sum "$S/mesa.lock" | cut -d' ' -f1)"
    echo "corepad_lock_sha256 $(sha256sum "$S/corepad.lock" | cut -d' ' -f1)"
    echo "libfm_qt_lock_sha256 $(sha256sum "$S/libfm-qt.lock" | cut -d' ' -f1)"
    echo "desktop_lock_sha256 $(sha256sum "$S/desktop.lock" | cut -d' ' -f1)"
    echo "build_lock_sha256 $(sha256sum "$S/build.lock" | cut -d' ' -f1)"
    echo "cargo_lock_sha256 $(sha256sum "$E/bridge/Cargo.lock" | cut -d' ' -f1)"
    for name in "$store"/neon/{libWPEWebKit-2.0.so.1,WPEWebProcess,libWPEInjectedBundle.so}; do
        echo "neon ${name##*/} $(sha256sum "$name" | cut -d' ' -f1)"
    done
    sed -n 's/^WPE /engine /p' log.engine
    awk -F'\t' '$1!="release" && NR>1 && $2 ~ /^(labwc|lxqt-panel|pcmanfm-qt|qt6-qtbase)$/ {print "version "$2" "$3}' "$S/desktop.lock"
    awk -F'\t' '$2=="rust" {print "version rustc "$3; exit}' "$S/build.lock"
    echo "host $(clang --version | head -1)"
    echo "host $(cargo --version)"
    echo "host $(mksquashfs -version | head -1)"
} >"$out/desktop.receipt"
step "done"
cat "$out/desktop.receipt"
