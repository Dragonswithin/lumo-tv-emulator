#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# After browser.py inside the same private project_step, before guest staging.
# Copy $TMPDIR/https-lab to /data/desktop/https-lab in the disposable guest.
# Change only leaf.key's owner inside that guest to the cage uid, mode 0600.
# Run the script via ask.sh, interpolating the HOST clock at invocation:
#   "TERMLAB=1 /data/cage 610 /https-lab/run.sh --utc $(date -u +%s)"
set -euo pipefail
umask 077
here=$(dirname "$(realpath "$0")")
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && $(pwd -P) == "$PWD" && -O . && $(stat -c %a .) == 700 ]]
[[ ! -e https-lab && ! -L https-lab ]]
source_dir=$PWD/web-data/lumo-extras/web-apps
[[ $(realpath "$source_dir") == "$source_dir" ]]
tmp=$(mktemp -d "$PWD/https-stage.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
cd "$tmp"
install -d -m 0755 out out/www
install -m 0755 "$here/https-loop.sh" out/run.sh
for site in plain medium heavy; do
    case $site in plain) count=0 ;; medium) count=36 ;; heavy) count=72 ;; esac
    base=$source_dir/$site/assets
    [[ $(realpath "$base") == "$base" && -d $base ]]
    files=("$base/index.html")
    for ((i=0; i<count; ++i)); do
        printf -v image 'hill%02d.png' "$i"
        files+=("$base/$image")
    done
    for file in "${files[@]}"; do [[ -f $file && ! -L $file ]]; done
    install -d -m 0755 "out/www/$site"
    install -m 0644 "${files[@]}" "out/www/$site/"
done

# New P-256 key pairs every run. The CA private key and CSR never leave
# this temporary directory. The web root contains only generated test data.
cat >fixture.cnf <<'CONF'
[req]
distinguished_name = name
prompt = no
[name]
CN = Disposable loopback CA
[issuer]
basicConstraints = critical,CA:TRUE,pathlen:0
keyUsage = critical,keyCertSign,cRLSign
subjectKeyIdentifier = hash
[server]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = IP:127.0.0.1,DNS:localhost
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid:always
CONF
epoch=$(date -u +%s)
start=$(date -u -d "@$((epoch-3600))" +%Y%m%d%H%M%SZ)
end=$(date -u -d "@$((epoch+172800))" +%Y%m%d%H%M%SZ)
validity=(-not_before "$start" -not_after "$end")
request=(openssl req -batch -new -config fixture.cnf -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc -sha256)
"${request[@]}" -x509 -extensions issuer "${validity[@]}" -keyout ca.key -out out/ca.pem
"${request[@]}" -subj /CN=localhost -keyout out/leaf.key -out leaf.csr
openssl x509 -req -in leaf.csr -CA out/ca.pem -CAkey ca.key -set_serial 2 \
    "${validity[@]}" -sha256 -extfile fixture.cnf -extensions server -out out/leaf.pem
openssl verify -no-CApath -no-CAstore -CAfile out/ca.pem -purpose sslserver \
    -verify_ip 127.0.0.1 out/leaf.pem
chmod 0644 out/{ca,leaf}.pem
chmod 0600 out/leaf.key
mv -T out "$TMPDIR/https-lab"
echo "Staged loopback fixture valid from $start through $end in private scratch"
