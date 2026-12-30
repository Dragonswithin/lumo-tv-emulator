#!/bin/bash
# The program inside the desktop image that talks to its owner: lumo-tv's
# bridge-guest at the revision desktop-image.sh pins, built by that project's
# desktop/build.sh against the image's own libraries. Part of desktop-image.sh:
# helper.sh REV, under TMPDIR, after desktop-extra/root exists. Writes
# $TMPDIR/helper-out/bridge-guest.
set -euo pipefail
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && $# == 1 ]]
git clone -q --shared --no-checkout "$LUMO_TV" helper
git -C helper checkout -q --detach "$1"
CARGO_BUILD_JOBS=4 LUMO_SOURCES=$LUMO_TV/sources \
    bash helper/desktop/build.sh helper "$TMPDIR/helper-out" "$TMPDIR/desktop-extra/root"
