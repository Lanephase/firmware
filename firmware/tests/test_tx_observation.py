"""Exercise the IDF-independent report state machine with a synthetic clock."""

from pathlib import Path
import subprocess
import tempfile
import unittest

C_SOURCES = Path(__file__).resolve().parent / "c"

ROOT = Path(__file__).resolve().parents[1]
RUNNER = (C_SOURCES / "tx_observation.c").read_text()


class TxObservationTest(unittest.TestCase):
    def test_completion_and_timeout(self):
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "check"
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "main",
                 "-x", "c", "-", "-o", exe], input=RUNNER, text=True, check=True
            )
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
