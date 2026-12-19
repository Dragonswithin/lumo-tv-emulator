#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Explicit download of build dependencies. No TV software or device access.
set -euo pipefail
umask 077
project=$(realpath "$(dirname "$0")/..")
target=${1:-"$project/sources"}
if [[ -L "$target" ]]; then
    echo "Refusing a symlink as the sources directory." >&2
    exit 1
fi
mkdir -p -- "$target"
cd -- "$target"
work=$(mktemp -d /var/tmp/lumo-tv.XXXXXXXX)
stage=
trap 'rm -rf -- "$work"; if [[ -n $stage ]]; then rm -f -- "$stage"; fi' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
while read -r digest file; do
    case "$file" in
        qemu-11.1.4.tar.xz) url="https://download.qemu.org/$file" ;;
        sdcc_4.5.0+dfsg.orig.tar.xz) url="https://deb.debian.org/debian/pool/main/s/sdcc/$file" ;;
        dtc-1:1.8.1-1-x86_64.pkg.tar.zst)
            url="https://archive.archlinux.org/packages/d/dtc/dtc-1%3A1.8.1-1-x86_64.pkg.tar.zst" ;;
        libslirp-4.9.8-1-x86_64.pkg.tar.zst)
            url="https://archive.archlinux.org/packages/l/libslirp/$file" ;;
        *) echo "Unknown dependency $file" >&2; exit 1 ;;
    esac
    if [[ -L $file || ( -e $file && ! -f $file ) ]]; then
        echo "Expected a regular file for $file" >&2
        exit 1
    fi
    if [[ ! -e $file ]]; then
        echo "Downloading $file"
        curl --disable --proto '=https' --proto-redir '=https' --fail --silent --show-error --location \
            --connect-timeout 25 --max-time 900 --retry 2 --output "$work/$file" "$url"
        (cd "$work"; printf '%s  %s\n' "$digest" "$file" | sha256sum --check --strict)
        stage=$(mktemp .download.XXXXXXXX)
        cp -- "$work/$file" "$stage"
        ln -T -- "$stage" "$file"
        rm -- "$stage"
        stage=
    fi
    printf '%s  %s\n' "$digest" "$file" | sha256sum --check --strict
done < "$project/tools/engines.sha256"
