#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Private guest experiment only. Keep the original manager's verified tree intact.
# Inputs: project_step TMPDIR, ARM hard-float glibc sysroot with static libseccomp.
set -euo pipefail
umask 077
study=$(cd -- "$(dirname -- "$0")" && pwd -P)
tv=$(cd -- "$study/../../lumo-tv" && pwd -P)
rev=cbc13e63841079483199b8bf0e6a80a66e2e2141
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $(pwd -P) == "$PWD" && -O . ]]
root=${WPE_SYSROOT:-$PWD/sysroot}
[[ $root == "$PWD/"* && -f $root/usr/include/seccomp.h ]]
out=$PWD/wpe-build
mkdir -p "$out"
[[ -d $out && -O $out && ! -L $out ]]
work=$(mktemp -d "$out/source.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
# Read the pinned blobs directly, independent of the TV checkout's worktree.
for name in launch.c filter.c relay.c ipc.h films.h; do
    git --no-replace-objects -C "$tv" show "$rev:web/runtime/$name" >"$name"
done

# Apply only to disposable desktop sources until the TV owner lands this.
cp "$study/launcher-watch.h" .
git apply --whitespace=error -p3 "$study/launcher-watch.patch"
view=$study/desktop-view.c
case ${1:-} in
    '') ;;
    --net-loss-fixture) python3 -B "$study/browser-net-fixture.py" ;;
    --links-fixture)
        (cd "$TMPDIR" && python3 -B "$study/browser-links.py" --hosts "$work" "${@:2}")
        view=$TMPDIR/links/study/desktop-view.c ;;
    *) exit 2 ;;
esac

# Match web/compile.sh with the single desktop switch for both binaries.
cc=(clang --target=arm-linux-gnueabihf -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
    --sysroot="$root" --gcc-toolchain="$root/usr" -fuse-ld=lld
    -std=gnu11 -Os -fPIE -ffunction-sections -fstack-protector-strong
    -D_FORTIFY_SOURCE=2 -Wl,--gc-sections,-z,relro,-z,now,-z,noexecstack
    -s -Wall -Wextra -Werror -Wno-unused-parameter -DLUMO_DESKTOP)
"${cc[@]}" -static launch.c filter.c -o launch -lseccomp
"${cc[@]}" -pie relay.c -o relay
chmod 755 launch relay
sha256sum launch relay
mv -fT launch "$out/launch"
mv -fT relay "$out/relay"

# The role fixture uses the very same IPC definitions as the launcher.
"${cc[@]}" -I"$work" -static "$study/role-check.c" -o role-check
chmod 755 role-check
sha256sum role-check
mv -fT role-check "$out/role-check"

# Reuse the TV builder's pinned hashes and cache, selecting only the five
# ARM headers. Runtime libraries come from the verified CPU release (web.py).
deps=$TMPDIR/view-deps
mkdir -p "$deps"
[[ -O $deps && ! -L $deps ]]
for name in fetch.py dependencies.lock; do
    git --no-replace-objects -C "$tv" show "$rev:web/$name" >"$name"
done
python3 -B - "$deps" <<'PY'
import os, sys
from pathlib import Path
import fetch

lines = Path("dependencies.lock").read_text().splitlines()
os.chdir(sys.argv[1])
Path("downloads").mkdir(exist_ok=True)
for package in ("libwpewebkit-2.0-dev", "libwpe-1.0-dev", "libgio-2.0-dev",
                "libsoup-3.0-dev", "libxkbcommon-dev"):
    [receipt] = [line for line in lines if line.endswith("_armhf.deb")
                 and Path(line.split()[1]).name.startswith(package + "_")]
    fetch.unpack(fetch.fetch(receipt))
PY
v=arm-linux-gnueabihf
if [[ ${1:-} == --links-fixture && ${2:-} == --relay ]]; then
    cc+=(-DLUMO_RELAY_FIXTURE)
fi
h=$deps/sysroot/usr/include
p=$deps/sysroot/usr/lib/$v
lib=$TMPDIR/web-data/lumo-extras/web/foreground/usr/lib/$v
"${cc[@]}" -I"$work" -I"$h" -I"$h/glib-2.0" -I"$h/wpe-1.0" -I"$h/wpe-webkit-2.0" \
    -I"$h/wpe-webkit-2.0/wpe-platform" -I"$h/libsoup-3.0" -I"$p/glib-2.0/include" \
    -pie "$view" -o view -L"$lib" -Wl,--allow-shlib-undefined \
    -l:libWPEWebKit-2.0.so.1 -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0 \
    -l:libgio-2.0.so.0 -l:libsoup-3.0.so.0
chmod 755 view
sha256sum view
mv -fT view "$out/view"
