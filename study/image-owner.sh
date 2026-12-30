#!/bin/bash
# Prepare what "image-guest.sh IMAGE open" times: a copy of IMAGE and the owner
# programs of one lumo-tv revision (desktop/build.sh there). Under
# project_step.py: image-owner.sh IMAGE TVREV OUT (an empty folder; the caller
# removes it). LUMO_TV names the lumo-tv checkout.
set -euo pipefail
umask 022
[[ $# == 3 ]] || { echo "usage: image-owner.sh IMAGE TVREV OUT" >&2; exit 2; }
image=$(realpath -e -- "$1")
rev=$2
out=$(realpath -e -- "$3")
S=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
tv=$(realpath -e -- "${LUMO_TV:-$HOME/Projects/lumo-tv}")
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . ]]

git clone -q --shared --no-checkout "$tv" tv
git -C tv checkout -q --detach "$rev"
LUMO_SOURCES=$tv/sources bash tv/desktop/build.sh arm "$TMPDIR/owner"
cp owner/{lumo-desktop,visit} "$out/"
echo "owner programs of $(git -C tv rev-parse --short HEAD)"

cp "$image" "$out/image"
