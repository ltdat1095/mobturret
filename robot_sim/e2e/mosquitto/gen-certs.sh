#!/bin/sh
# Throw-away PKI for the mTLS test broker (run.sh --tls), written to /certs
# (a compose volume; nothing on the host, nothing committed):
#   ca.crt                  test CA (stands in for IoT Core's CA)
#   broker.crt/.key         server cert, SAN mosquitto-tls + localhost
#   <cn>.crt/.key           one client cert per argument, CN = robot_id (or "server")
#   rogue-ca.crt, rogue.crt/.key   another CA + a CN=server client cert it signed
# RSA 2048 like IoT CreateKeysAndCertificate. Idempotent: existing files are
# kept, so re-running compose does not invalidate the broker's copy.
# Usage: gen-certs.sh <client CN>...
set -eu
cd /certs

ca() {  # <name> <CN>
  [ -f "$1.crt" ] && return 0
  openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 2 -subj "/CN=$2" \
    -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign,cRLSign \
    -keyout "$1.key" -out "$1.crt" 2>/dev/null
}
leaf() {  # <name> <CN> <ca name> <extensions, \n-separated>
  [ -f "$1.crt" ] && return 0
  printf '%b\n' "$4" > "$1.ext"
  openssl req -new -newkey rsa:2048 -nodes -subj "/CN=$2" -keyout "$1.key" -out "$1.csr" 2>/dev/null
  openssl x509 -req -sha256 -days 2 -in "$1.csr" -CA "$3.crt" -CAkey "$3.key" -CAcreateserial \
    -extfile "$1.ext" -out "$1.crt" 2>/dev/null
  rm -f "$1.csr" "$1.ext"
}

client='basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=clientAuth'
ca ca rse2e-test-ca
leaf broker mosquitto-tls ca \
  'basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:mosquitto-tls,DNS:localhost'
for cn in "$@"; do leaf "$cn" "$cn" ca "$client"; done
ca rogue-ca rse2e-rogue-ca
leaf rogue server rogue-ca "$client"
chmod 0644 ./*.crt
chmod 0600 ./*.key
echo "certs: $(ls | tr '\n' ' ')"
