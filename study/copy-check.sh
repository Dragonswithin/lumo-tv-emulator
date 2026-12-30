#!/bin/bash
# Only the SSH clipboard and display checks. Stage term-check.sh alongside
# terminal.sh, then use TERMLAB=1 /data/cage 610 -s 1920 ssh < copy-check.sh.
set -eu
[[ $EUID != 0 && $1 == 1920 && $2 == ssh && $XDG_RUNTIME_DIR == /run/user ]]
exec /bin/bash /usr/local/bin/term-check.sh 1920 ssh copy
