import csv
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class Storage(unittest.TestCase):
    def test_all_board_and_factory_layouts(self):
        for board in json.loads((ROOT / "images.json").read_text())["boards"]:
            for factory in (False, True):
                name = board["id"]
                with self.subTest(board=name, factory=factory), tempfile.TemporaryDirectory() as work:
                    probe = Path(work) / "probe.cmake"
                    probe.write_text(f'include("{ROOT}/board_identity.cmake")\ninclude("{ROOT}/storage.cmake")\n'
                                     'message("TABLE=${layout}")\n')
                    result = subprocess.run(["cmake", f"-DSDKCONFIG_DEFAULTS={ROOT}/boards/{name}.defaults",
                                             "-DLP_PRODUCTION_BOARD=" + (name if factory else ""),
                                             "-P", str(probe)], cwd=work, capture_output=True,
                                            text=True, check=True)
                    layout = result.stderr.split("TABLE=")[-1].strip()
                    fragment = (Path(work) / "lp_storage.defaults").read_text().splitlines()
                    self.assertIn(f'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="{layout}.csv"', fragment)
                    self.assertIn(f'CONFIG_ESPTOOLPY_FLASHSIZE="{board["flashMiB"]}MB"', fragment)
                    self.assertIn(f'CONFIG_ESPTOOLPY_FLASHSIZE_{board["flashMiB"]}MB=y', fragment)
                    rows = {}
                    end = 0x11000 if factory else 0x9000
                    with (ROOT / (layout + ".csv")).open() as source:
                        for row in csv.reader(line for line in source if not line.startswith("#")):
                            key, kind, subtype, offset, size, flags = map(str.strip, row)
                            start, length = int(offset, 0), int(size, 0)
                            self.assertGreaterEqual(start, end)
                            self.assertEqual(start % (65536 if kind == "app" else 4096), 0)
                            self.assertEqual(length % 4096, 0)
                            self.assertNotIn(key, rows)
                            rows[key] = (start, length)
                            end = start + length
                            if key == "nvs_keys":
                                self.assertEqual(flags, "encrypted")
                    self.assertEqual("nvs_keys" in rows, factory)
                    self.assertEqual(end, board["flashMiB"] << 20)
                    self.assertEqual(rows["nvs"], (end - 131072, 131072))
                    self.assertEqual(rows["ota_0"], (131072, end // 2 - 131072))
                    self.assertEqual(rows["ota_1"], (end // 2, rows["ota_0"][1]))

    def test_lab_write_reserve(self):
        program = """
#include "nvs_budget.h"
#include <assert.h>
int main(void) {
    assert(!lab_write_fits(0, 309));
    assert(!lab_write_fits(533, 309));
    assert(lab_write_fits(534, 309));
    assert(lab_write_fits(546, 512));
    assert(!lab_write_fits(4096, 513));
    assert(!lab_write_fits(4096, 0));
}
"""
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "budget"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "main",
                            "-x", "c", "-", "-o", exe], input=program, text=True, check=True)
            subprocess.run([exe], check=True)
