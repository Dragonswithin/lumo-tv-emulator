#!/bin/bash
# Input on stdin, reply on stdout. A single test operator at a time.
set -eu
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && -f ready && ! -e stop ]]
exec 8>client.lock
flock 8
cat >in
rm -f finished
printf '%s\n' "$1" > pending
mv pending command
for ((i=0;i<7500;i++)); do
    if [[ -s finished ]]; then
        cat errors >&2
        cat reply
        exit "$(cat finished)"
    fi
    sleep .1
done
exit 124
