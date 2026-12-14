#!/usr/bin/env python3
"""Sign an OTA application on an offline signer and verify the resulting image."""

import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path

from update_usb import MAX_APP_SIZE, read_signed_image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--private-key", required=True, type=Path, help="offline RSA-3072 PEM key")
    parser.add_argument("--public-key", required=True, type=Path, help="trusted RSA public key for this profile")
    parser.add_argument("application", type=Path, help="unsigned open-ota or production application")
    parser.add_argument("output", type=Path, help="new output file (must not already exist)")
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        parser.error("output already exists")
    if not 0 < args.application.stat().st_size <= MAX_APP_SIZE - 4096:
        parser.error("unsigned application leaves no room for the signature sector")
    with args.application.open("rb") as source:
        if source.read(1) != b"\xe9":
            parser.error("expected an ESP application binary")
    with tempfile.TemporaryDirectory() as work:
        signed = Path(work) / "signed.bin"
        subprocess.run(["espsecure", "sign-data", "--version", "2", "--keyfile",
                        str(args.private_key.resolve()), "--output", str(signed),
                        str(args.application.resolve())], check=True)
        subprocess.run(["espsecure", "verify-signature", "--version", "2", "--keyfile",
                        str(args.public_key.resolve()), str(signed)], check=True)
        data = read_signed_image(signed)
        with args.output.open("xb") as output:
            output.write(data)
    print(f"{hashlib.sha256(data).hexdigest()}  {args.output}")


if __name__ == "__main__":
    main()
