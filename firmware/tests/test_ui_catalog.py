"""Exercise the same compiler that runs during a display build."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CatalogTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.locales = self.root / "main/ui/locales"
        self.locales.mkdir(parents=True)
        for tag in ("en", "de"):
            shutil.copy(ROOT / "main/ui/locales" / f"{tag}.json", self.locales)
        shutil.copytree(ROOT / "main/ui/fonts", self.locales.parent / "fonts")
        (self.root / "scripts").mkdir()
        shutil.copy(ROOT / "scripts/ui_catalog.py", self.root / "scripts")

    def compiler(self, *args, error=None):
        result = subprocess.run([sys.executable, "scripts/ui_catalog.py", *args],
                                cwd=self.root, capture_output=True, text=True)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(error, result.stderr)
        else:
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_compact_roller_rejects_wide_language_name(self):
        path = self.locales / "de.json"
        data = json.loads(path.read_text())
        data["name"] = "W" * 9
        path.write_text(json.dumps(data))
        self.compiler(error="exceeds 148px")

    def test_new_language_uses_stable_id_independent_of_sort_order(self):
        self.compiler("--new", "af", "--name", "Afrikaans")
        path = self.locales / "af.json"
        draft = json.loads(path.read_text())
        self.assertEqual(draft["id"], 3)
        self.assertFalse(any(draft["strings"].values()))
        self.compiler(error="empty text")
        self.compiler("--new", "af", "--name", "Other", error="Catalog already exists")
        self.assertEqual(draft, json.loads(path.read_text()))
        draft["id"] = 17
        draft["strings"] = json.loads((self.locales / "en.json").read_text())["strings"]
        path.write_text(json.dumps(draft))
        self.compiler("--out", "tables")
        table = (self.root / "tables/languages.inc").read_text()
        self.assertIn('{ 17, "af" }', table)
        self.assertIn("Afrikaans", (self.root / "tables/translations.inc").read_text())
        (self.root / "test.c").write_text("""
#include "model.h"
#include <assert.h>
int main(void) {
    assert(lp_language_decode((const uint8_t *)"af") == 17);
    assert(lp_language_index(17) == 2);
    assert(lp_language_at(2) == 17);
    assert(lp_language_index(3) == -1);
    assert(lp_language_at(3) == LP_LANG_UNSET);
}
""")
        subprocess.run(["cc", "-I", "tables", "-I", str(ROOT / "main/ui"),
                        "test.c", str(ROOT / "main/ui/model.c"), "-o", "test"],
                       cwd=self.root, check=True)
        subprocess.run([str(self.root / "test")], check=True)

    def test_bad_catalogs_fail_the_build(self):
        path = self.locales / "de.json"
        original = json.loads(path.read_text())
        for fields, error in [
            ({"id": 1}, "NVS id"), ({"name": "W" * 24}, "exceeds"),
            ({"name": "☃"}, "missing glyphs"), ({"name": "A\nB"}, "line break"),
            ({"strings": {}}, "translation keys"),
        ]:
            with self.subTest(error=error):
                path.write_text(json.dumps({**original, **fields}))
                self.compiler(error=error)
        path.write_text('{"id":1,"id":2}')
        self.compiler(error="duplicate key")
