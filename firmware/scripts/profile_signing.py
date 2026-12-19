"""Profile-specific signing on a trusted host. Private PEM data stays inside fnox's child."""
import argparse
import hashlib
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile

import variants

ROOT = Path(__file__).resolve().parents[1]
# Signing product -> OTA image mode, from variants/variants.json.
PROFILES = {product: entry["otaMode"] for product, entry in variants.products().items()}
PSS = ["-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:32",
       "-sigopt", "rsa_mgf1_md:sha256"]
# fnox runs outside the checkout. Only this process receives the requested key.
# OpenSSL inherits no secrets and reads the PEM through a pipe.
CHILD = """
import os, subprocess, sys
key = os.environ.pop(sys.argv[1]).encode()
sys.exit(subprocess.run(sys.argv[2:], input=key, env={"PATH": os.environ["PATH"]}).returncode)
"""


def public(profile):
    return ROOT / (profile + "-public.pem")


def _fnox_signature(name, command, size):
    env = {"HOME": str(Path.home()), "PATH": os.environ["PATH"]}
    result = subprocess.run(
        ["fnox", "--no-daemon", "--non-interactive", "exec", "--only", name, "--",
         sys.executable, "-I", "-S", "-c", CHILD, name, "openssl", *command],
        cwd="/", env=env, capture_output=True)
    if result.returncode or len(result.stdout) != size:
        raise ValueError(f"Unable to sign with {name}. Check fnox and OpenSSL 3.")
    return result.stdout


def sign(profile, source):
    name = "LANEPHASE_" + profile.upper() + "_RSA3072_PEM"
    return _fnox_signature(name, ["dgst", "-sha256", "-sign", "/dev/stdin",
                                  *PSS, str(source.resolve())], 384)


def sign_index(source):
    return _fnox_signature("LANEPHASE_INDEX_ED25519_PEM",
                           ["pkeyutl", "-sign", "-rawin", "-inkey", "/dev/stdin",
                            "-in", str(source.resolve())], 64)


def matches(profile, data, signature):
    return subprocess.run(
        ["openssl", "dgst", "-sha256", "-verify", public(profile),
         "-signature", signature, *PSS, data], capture_output=True).returncode == 0


def self_test():
    with tempfile.TemporaryDirectory() as work:
        source, signature = Path(work)/"challenge", Path(work)/"signature"
        source.write_bytes(b"Lanephase profile self-test\0" + secrets.token_bytes(64))
        for profile in PROFILES:
            signature.write_bytes(sign(profile, source))
            for other in PROFILES:
                if matches(other, source, signature) != (other == profile):
                    raise ValueError("Invalid or shared signing identity")
            print(profile, "RSA-3072 self-test and cross-profile rejection passed")


def validate_input(profile, board, version, data, settings):
    from build_images import expected_settings
    from release_index import TAG, slot_size
    from board_contract import require_profile
    require_profile(board, profile)
    if profile not in PROFILES or not TAG.fullmatch("v" + version):
        raise ValueError("Unknown signing profile or unstable version")
    label = variants.digest_label(profile, board)
    descriptor = version + "@" + hashlib.sha256(label.encode()).hexdigest()[:12]
    if (len(data) < 80 or len(data) > slot_size(board) - 4096
            or data[0] != 233 or data[12:14] != b"\x17\0"
            or data[48:80].split(b"\0")[0] != descriptor.encode()
            or data[-4096:-4094] == b"\xe7\x02"):
        raise ValueError("Wrong firmware image, profile, capacity or version")
    variant = {"community": "open-ota", "lab": "lab", "production": "production"}[profile]
    required = set(expected_settings([ROOT/"variants"/(variant+".defaults"),
                                      ROOT/"boards"/(board+".defaults")]))
    required.update({"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y", "CONFIG_SECURE_SIGNED_ON_UPDATE=y"})
    if profile != "production":
        required.add("# CONFIG_SECURE_FLASH_ENC_ENABLED is not set")
    if not required.issubset(settings):
        raise ValueError("Signing profile does not match the build configuration")


def sign_app(args):
    from build_images import require_release_board
    require_release_board(args.board)
    build = args.build
    data = (build/"lanephase-firmware.bin").read_bytes()
    validate_input(args.profile, args.board, args.version, data,
                   set((build/"sdkconfig").read_text().splitlines()))
    path = args.out / (args.board + ".bin")
    if path.exists() or path.is_symlink():
        raise FileExistsError(path)
    args.out.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        source, signature, output = (Path(work)/n for n in ("app.bin", "app.sig", "signed.bin"))
        source.write_bytes(data + b"\xff" * (-len(data) % 4096))
        signature.write_bytes(sign(args.profile, source))
        if not matches(args.profile, source, signature):
            raise ValueError("Signature does not match the pinned public key")
        subprocess.run(["espsecure", "sign-data", "--version", "2", "--pub-key",
                        public(args.profile), "--signature", signature,
                        "--output", output, source], check=True)
        verify_app(args.profile, output)
        with path.open("xb") as target:
            target.write(output.read_bytes())
    print(path, hashlib.sha256(path.read_bytes()).hexdigest())


def verify_app(profile, path):
    subprocess.run(["espsecure", "verify-signature", "--version", "2",
                    "--keyfile", public(profile), path], check=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="action", required=True)
    sub.add_parser("self-test")
    app = sub.add_parser("sign")
    app.add_argument("--profile", choices=PROFILES, required=True)
    app.add_argument("--board", required=True)
    app.add_argument("--version", required=True)
    app.add_argument("--build", required=True, type=Path)
    app.add_argument("--out", required=True, type=Path)
    opts = cli.parse_args()
    if opts.action == "self-test":
        self_test()
    else:
        sign_app(opts)
