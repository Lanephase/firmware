#!/usr/bin/env bash
# Host-only release exercise. The caller creates a private temporary directory.
set -euo pipefail
umask 077
work=$1
board=${CITS_BOARD:?}
mkdir "$work/signed"
openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$work/app.pem"
openssl pkey -in "$work/app.pem" -pubout -out "$work/app.pub"
openssl genpkey -algorithm Ed25519 -out "$work/index.pem"
openssl pkey -in "$work/index.pem" -pubout -out "$work/index.pub"
python3 scripts/sign_ota.py --private-key "$work/app.pem" --public-key "$work/app.pub" \
    "$work/images/$board.unsigned.bin" "$work/signed/$board.bin"
python3 scripts/release_index.py package --source "$work/images" --out "$work/index" \
    --private "$work/index.pem" --public "$work/index.pub" --board "$board" \
    --open-ota "$work/signed" --open-ota-public "$work/app.pub"
openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$work/other.pem"
openssl pkey -in "$work/other.pem" -pubout -out "$work/other.pub"
if espsecure verify-signature --version 2 --keyfile "$work/other.pub" "$work/signed/$board.bin"; then
  echo 'Image accepted with an unrelated key' >&2
  exit 1
fi
printf '\001' | dd of="$work/signed/$board.bin" bs=1 seek=0 conv=notrunc status=none
if espsecure verify-signature --version 2 --keyfile "$work/app.pub" "$work/signed/$board.bin"; then
  echo 'Modified image accepted' >&2
  exit 1
fi
echo 'Signed-open OTA package and negative checks passed.'
