"""Integration check with ephemeral, untrusted keys only."""
import argparse
from pathlib import Path
import subprocess
import tempfile
import lpfw


def reject(image, public, problem):
    result = subprocess.run(["espsecure", "verify-signature", "--version", "2", "--keyfile", public, image],
                            capture_output=True)
    if result.returncode == 0:
        raise AssertionError(f"Signed image {problem}")


def exercise(root, builds, board, version):
    def generate(name, algo):
        key = root / (name + ".pem")
        pub = key.with_suffix(".pub")
        subprocess.run(["openssl", "genpkey", "-quiet", "-algorithm", *algo, "-out", key], check=True)
        subprocess.run(["openssl", "pkey", "-in", key, "-pubout", "-out", pub], check=True)
        return key, pub

    private, public = generate("test", ["Ed25519"])
    jobs = []
    keys = {}
    for profile, path in builds:
        key, keys[profile] = generate(profile, ["RSA", "-pkeyopt", "rsa_keygen_bits:3072"])
        image = root / (profile + ".bin")
        subprocess.run(["python3", "scripts/sign_ota.py", "--private-key", key, "--public-key",
                        keys[profile], Path(path)/"lanephase-firmware.bin", image], check=True)
        jobs.append((board, profile, path, image))
        reject(image, generate("other-" + profile, ["RSA", "-pkeyopt", "rsa_keygen_bits:3072"])[1],
               "accepted with an unrelated key")
        tampered = root / (profile + ".tampered.bin")
        tampered.write_bytes(bytes([image.read_bytes()[0] ^ 1]) + image.read_bytes()[1:])
        reject(tampered, keys[profile], "accepted after modification")
    out = root/"packages"
    tag = "v"+version
    lpfw.create(tag, jobs, out, private, keys)
    lpfw.verify(out, public, tag, keys)
    sample = next(out.glob("*.lpfw"))
    data = sample.read_bytes()
    sample.write_bytes(data+b"!")
    try:
        lpfw.verify(out, public, tag, keys)
    except ValueError:
        pass
    else:
        raise AssertionError("extended ZIP accepted")
    sample.write_bytes(data)
    for pem in root.glob("*.pem"):
        pem.unlink()
    print("LPFW verification passed", list(keys))


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("--build", nargs=2, action="append", required=True)
    cli.add_argument("--board", required=True)
    cli.add_argument("--version", required=True)
    a = cli.parse_args()
    with tempfile.TemporaryDirectory() as work:
        exercise(Path(work), a.build, a.board, a.version)
