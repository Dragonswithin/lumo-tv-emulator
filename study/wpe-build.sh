#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Private guest experiment only. Keep the original manager's verified tree intact.
# Inputs: project_step TMPDIR, ARM hard-float glibc sysroot with static libseccomp.
set -euo pipefail
umask 077
study=$(cd -- "$(dirname -- "$0")" && pwd -P)
tv=$(cd -- "${LUMO_TV:-$study/../../lumo-tv}" && pwd -P)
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
observe=()
case ${1:-} in
    ''|--net-order) ;;
    --net-observe|--net-hops|--net-control|--net-stacks|--net-stack-control)
        cp "$study/net-logging.h" .
        observe=(-DLUMO_NET_OBSERVE)
        python3 -B - <<'PY'
from pathlib import Path
src = Path("launch.c")
text = src.read_text()
for old, new in [
    ('"HOME=/tmp/session",', '"HOME=/tmp/session", "WEBKIT_DEBUG=Process=debug,ProcessSuspension=debug", "WEBKIT_DEBUG_OUTPUT=stderr",'),
    ('CHECK(dup2(sink, STDERR_FILENO));',
     'CHECK(dup2(role == UI || role == NET ? diagnostic[role].writer : sink, STDERR_FILENO));'),
    ('return supervise_roles(pids, &stopping);',
     'int result = supervise_roles(pids, &stopping);\n'
     '    if (result == NET_LOST) lab_finish(&pids[NET]);\n'
     '    return result;')]:
    if text.count(old) != 1:
        raise SystemExit("Unexpected lab launcher")
    text = text.replace(old, new)
src.write_text(text)
PY
        if [[ $1 != --net-observe ]]; then
            observe+=(-DLUMO_NET_HOPS)
            if [[ $1 == *-control ]]; then observe+=(-DLUMO_FAST_CONTROL); fi
            if [[ $1 == --net-stack* ]]; then observe+=(-DLUMO_NET_STACKS); fi
            python3 -B - <<'PY'
from pathlib import Path
p = Path("relay.c")
s = p.read_text()
for old, new in (
    ("    transfer(ch, &fd, &id, 1);", """    struct stat endpoint;
    CHECK(fstat(fd, &endpoint));
    transfer(ch, &fd, &id, 1);"""),
    ("    // Remain as the WebKit child", """    extern void lab_relay(unsigned, int, int);
    if (role == NET) lab_relay((unsigned)endpoint.st_ino, ch, watch);
    // Remain as the WebKit child"""),
):
    if s.count(old) != 1:
        raise SystemExit("Unexpected lab relay")
    s = s.replace(old, new)
p.write_text(s)
PY
        fi
        ;;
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
"${cc[@]}" "${observe[@]}" -static launch.c filter.c -o launch -lseccomp
if ((${#observe[@]})); then
    "${cc[@]}" -static "$study/net-observe.c" -o net-observe
    mv -fT net-observe "$out/net-observe"
fi
if ((${#observe[@]} > 1)); then
    "${cc[@]}" -pie relay.c -DHOP_ROLE=1 "$study/net-hop.c" -pthread -o relay
else
    "${cc[@]}" -pie relay.c -o relay
fi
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
headers=(-I"$work" -I"$h" -I"$h/glib-2.0" -I"$h/wpe-1.0" -I"$h/wpe-webkit-2.0" \
    -I"$h/wpe-webkit-2.0/wpe-platform" -I"$h/libsoup-3.0" -I"$p/glib-2.0/include")
libs=(-L"$lib" -Wl,--allow-shlib-undefined \
    -l:libWPEWebKit-2.0.so.1 -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0 \
    -l:libgio-2.0.so.0 -l:libsoup-3.0.so.0)
hop=()
if [[ ${1:-} == --net-order ]]; then
    "${cc[@]}" "${headers[@]}" -pie "$study/net-order.c" -pthread -ldl \
        -Wl,--export-dynamic,--no-as-needed "${libs[@]}" -o net-order
    "${cc[@]}" -static "$study/net-order-run.c" -o net-order-run
    install -m755 net-order net-order-run "$out/"
fi
if ((${#observe[@]} > 1)); then
    hop=("$study/net-hop.c" -Wl,--export-dynamic -pthread -ldl)
    "${cc[@]}" "${headers[@]}" -pie "${observe[@]}" -DHOP_ROLE=2 "${hop[@]}" -o net-worker "${libs[@]}"
    install -m755 net-worker "$out/net-worker"
    hop+=(-DHOP_ROLE=0 -Wl,--wrap=main)
else
    "${cc[@]}" "${headers[@]}" -pie "$study/net-main.c" -o net-worker "${libs[@]}"
    readelf -Ws "$lib/libWPEWebKit-2.0.so.1" > exported
    grep -qw _ZN6WebKit18NetworkProcessMainEiPPc exported
    install -m755 net-worker "$out/net-worker"
fi
"${cc[@]}" "${headers[@]}" -I"$study" -pie "$view" "${hop[@]}" -o view "${libs[@]}"
chmod 755 view
sha256sum view
mv -fT view "$out/view"
