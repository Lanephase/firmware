"""Generate offline cross-client fixtures. Only disposable test keys are used."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import tomllib

from ci_lpfw import exercise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", required=True)
    parser.add_argument("--profile", choices=["community", "lab", "production"], required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    version = tomllib.loads(Path("Cargo.toml").read_text())["package"]["version"]
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        exercise(root, [(args.profile, args.build)], args.board, version)
        args.out.mkdir(exist_ok=False)
        subprocess.run(["openssl", "pkey", "-pubin", "-in", root / "test.pub", "-outform",
                        "DER", "-out", args.out / "test.der"], check=True)
        shutil.copytree(root / "packages", args.out / "packages")


if __name__ == "__main__":
    main()
