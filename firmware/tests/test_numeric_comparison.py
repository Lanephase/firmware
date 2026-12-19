"""Run the actual host callbacks against deterministic clock and SMP doubles."""

import subprocess
import tempfile
import unittest
from pathlib import Path

C_SOURCES = Path(__file__).resolve().parent / "c"

SOURCE = Path(__file__).resolve().parents[1] / "main/lp_ble.c"

STUBS = (C_SOURCES / "numeric_comparison_stubs.c").read_text()

CHECKS = (C_SOURCES / "numeric_comparison_checks.c").read_text()


class NumericComparisonTests(unittest.TestCase):
    def test_scoped_touch_confirmation(self):
        code = SOURCE.read_text()
        callbacks = code[code.index("static void on_enrollment_timeout("):
                         code.index("void lp_ble_compare(")]
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "comparison"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-x", "c", "-", "-o", str(binary)], check=True,
                           input=STUBS + callbacks + CHECKS, text=True)
            subprocess.run([str(binary)], check=True)
