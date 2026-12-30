#!/bin/sh
# This menu item has no power service. Let the editor ask about its own work.
set -eu
mkdir "$XDG_RUNTIME_DIR/returning" 2>/dev/null || exit 0
trap 'rmdir "$XDG_RUNTIME_DIR/returning"' EXIT
/usr/local/bin/bridge-guest --return
