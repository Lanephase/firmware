"""Rebuild only the non-ASCII glyphs required by the display catalogs."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

UI = Path(__file__).resolve().parents[1] / "main/ui"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("lvgl", type=Path, help="LVGL 9.4.0 source directory")
args = parser.parse_args()
symbols = set()
for path in (UI / "locales").glob("*.json"):
    catalog = json.loads(path.read_text(encoding="utf-8"))
    for text in [catalog["name"], *catalog["strings"].values()]:
        symbols.update(char for char in text if ord(char) > 127)

with tempfile.TemporaryDirectory() as work:
    font = "Montserrat-Medium.ttf"
    shutil.copy(args.lvgl / "scripts/built_in_font" / font, work)
    outputs = {}
    for size in (12, 14, 16, 20, 24):
        name = f"lp_{size}.c"
        subprocess.run(["lv_font_conv", "--font", font, "--symbols", "".join(sorted(symbols)),
                        "--bpp", "4", "--size", str(size), "--format", "lvgl",
                        "--no-compress", "--no-prefilter", "-o", name], cwd=work, check=True)
        source = (Path(work) / name).read_text(encoding="utf-8")
        outputs[name] = source.replace('"lvgl/lvgl.h"', '"lvgl.h"').rstrip() + "\n"
    for name, source in outputs.items():
        (UI / "fonts" / name).write_text(source, encoding="utf-8")
