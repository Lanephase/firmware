#!/usr/bin/env bash
# One isolated matrix cell. Never use a release environment or a persistent key.
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
case "$1" in
  open-ota)
    version=$(python3 -c 'import tomllib; print(tomllib.load(open("Cargo.toml", "rb"))["package"]["version"])')
    python3 scripts/build_images.py --open-ota --version "$version" --board "$CITS_BOARD" --out "$work/images"
    bash scripts/ci_open_ota.sh "$work"
    ;;
  development)
    version=$(python3 -c 'import tomllib; print(tomllib.load(open("Cargo.toml", "rb"))["package"]["version"])')
    python3 scripts/build_images.py --version "$version" --board "$CITS_BOARD" --out "$work/images"
    openssl genpkey -algorithm Ed25519 -out "$work/test.pem"
    openssl pkey -in "$work/test.pem" -pubout -out "$work/test.pub"
    python3 scripts/release_index.py package --source "$work/images" --out "$work/index" \
      --private "$work/test.pem" --public "$work/test.pub" --board "$CITS_BOARD"
    ;;
  production|rx-only)
    export CITS_VARIANT="$1"
    source scripts/board.sh
    idf.py "${idf_args[@]}" build
    if [[ "$1" == rx-only ]]; then
      grep -qx 'CONFIG_CITS_RX_ONLY=y' "$build_dir/sdkconfig"
      riscv32-esp-elf-nm "$build_dir/cits-to-go-firmware-rs.elf" > "$work/symbols"
      if grep -Eq ' (cits_wifi_80211_tx|radio_worker)$' "$work/symbols"; then
        echo 'Unexpected transmitter symbol in receive-only build' >&2
        exit 1
      fi
      exit 0
    fi
    grep -qx 'CONFIG_SECURE_BOOT=y' "$build_dir/sdkconfig"
    openssl genpkey -quiet -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$work/private.pem"
    openssl pkey -in "$work/private.pem" -pubout -out "$work/public.pem"
    python3 scripts/sign_ota.py --private-key "$work/private.pem" --public-key "$work/public.pem" \
      "$build_dir/cits-to-go-firmware-rs.bin" "$work/signed.bin"
    printf '\001' | dd of="$work/signed.bin" bs=1 seek=0 conv=notrunc status=none
    if espsecure verify-signature --version 2 --keyfile "$work/public.pem" "$work/signed.bin"; then
      echo 'Modified OTA image unexpectedly passed verification' >&2
      exit 1
    fi
    ;;
  *) echo 'Unknown CI profile' >&2; exit 2 ;;
esac
