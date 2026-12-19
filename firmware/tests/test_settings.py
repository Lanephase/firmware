"""Run the production settings codec and persistence logic against in-memory NVS."""

import json
from pathlib import Path
import subprocess
import tempfile
import unittest

C_SOURCES = Path(__file__).resolve().parent / "c"

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = json.loads((ROOT.parent / "protocol/receiver-settings.json").read_text())
EXTENSION = json.loads((ROOT.parent / "protocol/receiver-settings-extension.json").read_text())

RUNNER = (C_SOURCES / "settings.c").read_text()

EXTENSION_RUNNER = (C_SOURCES / "settings_extension.c").read_text()


class SettingsTests(unittest.TestCase):
    def run_wire_and_storage(self, extended):
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            (folder / "freertos").mkdir()
            for header in ("sdkconfig", "esp_system", "esp_timer", "nvs",
                           "freertos/FreeRTOS", "freertos/semphr"):
                (folder / (header + ".h")).touch()
            schema = EXTENSION if extended else CONTRACT
            vectors = "".join(f'unsigned char {name}[]={{' + ','.join(map(str, data)) + '};\n'
                              for name, data in schema["vectors"].items())
            subprocess.run(["python3", str(ROOT / "scripts/board_contract.py"), "header",
                            "waveshare-c5-touch-lcd-169", str(folder / "lp_controls.h")], check=True)
            program = RUNNER if not extended else RUNNER.split("int main(void)", 1)[0] + EXTENSION_RUNNER
            (folder / "test.c").write_text(vectors + program)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-DCONFIG_LP_UI=1", "-DLP_SETTINGS_BOARD=3", "-DLP_SETTINGS_FLAGS=127",
                            f"-DCONFIG_LP_FEATURE_STATUS_LIGHT={int(extended)}",
                            "-I.", "-I", str(ROOT / "main"), "test.c", "-o", "test"], cwd=folder, check=True)
            subprocess.run([str(folder / "test")], cwd=folder, check=True)

    def test_wire_and_storage(self):
        self.run_wire_and_storage(False)

    def test_extension_wire_and_legacy_storage_migration(self):
        self.run_wire_and_storage(True)

    def test_profiles(self):
        boards = json.loads((ROOT / "images.json").read_text())["boards"]
        self.assertEqual(len({b["settings"]["code"] for b in boards}), len(boards))
        for board in boards:
            settings = board["settings"]
            self.assertEqual(settings["version"], CONTRACT["version"])
            self.assertTrue(1 <= settings["code"] <= 255)
            defaults = (ROOT / "boards" / (board["id"] + ".defaults")).read_text()
            flags = 28
            if "CONFIG_LP_BOARD_WAVESHARE_TOUCH_169=y" in defaults:
                flags = 127
            elif "CONFIG_LP_BOARD_WAVESHARE_LCD_147=y" in defaults:
                flags = 61
            self.assertEqual(settings["flags"], flags)
        for i, lang in enumerate(CONTRACT["languages"], 1):
            self.assertEqual(json.loads((ROOT / "main/ui/locales" / (lang + ".json")).read_text())["id"], i)
