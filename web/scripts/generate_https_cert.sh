#!/usr/bin/env bash
set -euo pipefail

WEB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CERT_DIR="$WEB_DIR/certs"
WEB_ROOT="${WEB_ROOT:-/home/lychee/ces-vlog-demo}"
DEVICE_IP="${DEVICE_IP:-192.168.0.15}"

umask 077
mkdir -p "$CERT_DIR" "$WEB_ROOT"

if [[ -s "$CERT_DIR/ca.crt" && -s "$CERT_DIR/server.crt" && -s "$CERT_DIR/server.key" ]] &&
   openssl x509 -checkend 604800 -noout -in "$CERT_DIR/server.crt" >/dev/null 2>&1 &&
   openssl verify -CAfile "$CERT_DIR/ca.crt" "$CERT_DIR/server.crt" >/dev/null 2>&1; then
  install -m 0644 "$CERT_DIR/ca.crt" "$WEB_ROOT/ces-vlog-demo-ca.crt"
  echo "existing CES Vlog HTTPS certificate is valid"
  exit 0
fi

openssl req -x509 -newkey rsa:3072 -sha256 -nodes -days 3650 \
  -keyout "$CERT_DIR/ca.key" -out "$CERT_DIR/ca.crt" \
  -subj "/CN=CES Vlog Demo Local CA" \
  -addext "basicConstraints=critical,CA:TRUE,pathlen:0" \
  -addext "keyUsage=critical,keyCertSign,cRLSign" \
  -addext "subjectKeyIdentifier=hash"

openssl req -newkey rsa:2048 -sha256 -nodes \
  -keyout "$CERT_DIR/server.key" -out "$CERT_DIR/server.csr" \
  -subj "/CN=$DEVICE_IP"

printf '%s\n' \
  "basicConstraints=critical,CA:FALSE" \
  "keyUsage=critical,digitalSignature,keyEncipherment" \
  "extendedKeyUsage=serverAuth" \
  "subjectAltName=IP:$DEVICE_IP,DNS:n1-655.local" \
  "subjectKeyIdentifier=hash" \
  "authorityKeyIdentifier=keyid,issuer" >"$CERT_DIR/server.ext"

openssl x509 -req -sha256 -days 365 \
  -in "$CERT_DIR/server.csr" \
  -CA "$CERT_DIR/ca.crt" -CAkey "$CERT_DIR/ca.key" -CAcreateserial \
  -extfile "$CERT_DIR/server.ext" -out "$CERT_DIR/server.crt"

chmod 0600 "$CERT_DIR/ca.key" "$CERT_DIR/server.key"
install -m 0644 "$CERT_DIR/ca.crt" "$WEB_ROOT/ces-vlog-demo-ca.crt"

openssl verify -CAfile "$CERT_DIR/ca.crt" "$CERT_DIR/server.crt"
openssl x509 -in "$CERT_DIR/ca.crt" -noout -fingerprint -sha256
echo "CA download=http://$DEVICE_IP:8090/ces-vlog-demo-ca.crt"
