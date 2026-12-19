"""Compile the portable UI state reducer independently of ESP-IDF and LVGL."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

C_SOURCES = Path(__file__).resolve().parent / "c"

FIRMWARE = Path(__file__).resolve().parents[1]
PROGRAM = (C_SOURCES / "ui_model.c").read_text()


class UiStateTests(unittest.TestCase):
    def test_device_events_select_screens_and_safe_actions(self):
        with tempfile.TemporaryDirectory() as work:
            source = Path(work) / "test.c"
            binary = Path(work) / "ui-test"
            source.write_text(PROGRAM)
            subprocess.run([sys.executable, str(FIRMWARE / "scripts/ui_catalog.py"),
                            "--out", work], check=True)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", work, "-I", str(FIRMWARE / "main/ui"), str(source),
                 str(FIRMWARE / "main/ui/model.c"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)
