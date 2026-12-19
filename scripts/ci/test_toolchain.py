"""Every toolchain pin must agree with firmware/rust-toolchain.toml and the Docker image."""
from pathlib import Path
import re
import tomllib
import unittest

FIRMWARE = Path(__file__).resolve().parents[2] / "firmware"


def found(path, pattern):
    matches = set(re.findall(pattern, (FIRMWARE / path).read_text()))
    if not matches:
        raise AssertionError(f"No toolchain pin found in {path}")
    return matches


class Toolchain(unittest.TestCase):
    def test_rust_pins_agree(self):
        rust = tomllib.loads((FIRMWARE / "rust-toolchain.toml").read_text())["toolchain"]["channel"]
        self.assertEqual(found("Dockerfile", r"--default-toolchain (\S+)"), {rust})
        self.assertEqual(found("flake.nix", r'rust-bin\.stable\."([^"]+)"'), {rust})
        msrv = tomllib.loads((FIRMWARE / "Cargo.toml").read_text())["package"]["rust-version"]
        self.assertTrue(rust.startswith(msrv + "."), (rust, msrv))

    def test_esp_idf_pins_agree(self):
        idf, = found("Dockerfile", r"FROM espressif/idf:v(\d+\.\d+\.\d+)@sha256:[0-9a-f]{64}")
        self.assertEqual(found("flake.nix", r"esp-idf-v?(\d+\.\d+\.\d+)"), {idf})
        self.assertEqual(found("flake.nix", r"'v(\d+\.\d+\.\d+)'"), {idf})
        self.assertEqual(found("flake.nix", r"download/v(\d+\.\d+\.\d+)/"), {idf})
        self.assertEqual(found("nix/activate.sh", r"ESP_IDF_VERSION=(\S+)"), {idf})
        major, minor, patch = idf.split(".")
        self.assertEqual(found("main/platform.c", r"ESP_IDF_VERSION_VAL\((\d+), (\d+), (\d+)\)"),
                         {(major, minor, patch)})


if __name__ == "__main__":
    unittest.main()
