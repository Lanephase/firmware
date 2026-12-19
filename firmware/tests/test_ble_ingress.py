"""Run the BLE ingress callback with a bounded fake consumer."""

from pathlib import Path
import subprocess
import tempfile
import unittest

C_SOURCES = Path(__file__).resolve().parent / "c"

ROOT = Path(__file__).resolve().parents[1]
RUNNER = (C_SOURCES / "ble_ingress.c").read_text()


class BleIngress(unittest.TestCase):
    def test_complete_and_partial_chunk_loss(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "ingress"
            subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main"),
                 "-x", "c", "-", "-o", str(binary)],
                input=RUNNER, text=True, check=True,
            )
            subprocess.run([str(binary)], check=True)
