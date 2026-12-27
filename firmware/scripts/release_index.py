"""Board catalog preview and independent release verification. Never creates a release."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import subprocess
import struct

import variants
import board_contract
import ui_catalog

ROOT = Path(__file__).resolve().parents[1]
INDEX = "firmware-index.json"
SIG = INDEX + ".sig"
TAG = re.compile(r"v(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)")
LIMITS = {0x2000: 0x8000, 0x8000: 0x9000, 0x10000: 0x12000, 0x20000: None}


def catalog():
    boards = board_contract.catalog()
    languages = [dict(id=data["id"], tag=tag, name=data["name"])
                 for tag, data in ui_catalog.read_catalog(ui_catalog.UI / "locales")]
    for board in boards:
        png = (ROOT / "artwork" / (board["id"] + ".png")).read_bytes()
        if not png.startswith(b"\x89PNG\r\n\x1a\n") or not 33 <= len(png) <= 160000 or png[12:16] != b"IHDR":
            raise ValueError("Invalid board illustration")
        width, height = struct.unpack_from(">II", png, 16)
        if not (1 <= width <= 1024 and 1 <= height <= 1024 and width * height <= 524288):
            raise ValueError("Board illustration exceeds the app's pixel budget")
        if board.get("display"):
            board["contract"]["controls"]["languages"] = languages
        board["png"] = base64.b64encode(png).decode()
    return boards


def slot_size(board):
    sizes = {b["id"]: b["flashMiB"] for b in json.loads((ROOT / "images.json").read_text())["boards"]}
    capacity = sizes.get(board)
    if capacity not in (4, 8, 16):
        raise ValueError("Unsupported board or flash capacity")
    return (capacity * 1024 * 1024 - 0x40000) // 2


def validate(image, data, version):
    slot = slot_size(image["board"])
    entry = variants.for_mode(image["mode"])
    if entry.get("product"):
        board_contract.require_profile(image["board"], entry["product"])
    label = variants.digest_label(entry.get("product"), image["board"])
    version += "@" + hashlib.sha256(label.encode()).hexdigest()[:12]
    if (image["chip"] != "esp32c5" or len(data) != image["size"]
            or hashlib.sha256(data).hexdigest() != image["sha256"]):
        raise ValueError("Invalid image digest or target")
    if image["mode"] == entry.get("otaMode"):
        if not 8192 <= len(data) <= slot or len(data) % 4096 or data[-4096:-4094] != b"\xe7\x02":
            raise ValueError("Expected signed OTA image")
        # ESP-IDF trusts the first RSA block on an owner-flashable board.
        # espsecure accepts a match in any block, so exclude multi-key inputs here.
        if entry["profile"] == 1 and data[-4096+1216:] != b"\xff" * (4096-1216):
            raise ValueError("Signed-open OTA requires exactly one RSA signature in block zero")
        app = data
    elif image["mode"] == entry.get("recoveryMode"):
        if [s["offset"] for s in image["segments"]] != list(LIMITS):
            raise ValueError("Unexpected flash offsets")
        for segment in image["segments"]:
            start, size = segment["offset"], segment["size"]
            if not 0 < size <= min(len(data), LIMITS[start] or 0x20000 + slot) - start or (start == 65536 and size != 8192):
                raise ValueError("Unexpected flash size")
        layout = [(1, 1, 0xf000, 0x1000), (1, 0, 0x10000, 8192),
                  (0, 16, 0x20000, slot), (0, 17, 0x20000 + slot, slot),
                  (1, 2, 0x20000 + 2 * slot, 0x20000)]
        if data[0x8042:0x8044] == b"\x01\x40":
            layout.insert(2, (1, 0x40, 0x12000, 0xe000))
        end = 0x8000 + len(layout) * 32
        if len(data) > 0x20000 + slot:
            raise ValueError("Recovery image exceeds first application slot")
        if (image["segments"][0]["size"] < 24 or image["segments"][1]["size"] < 192
                or image["segments"][3]["size"] < 80
                or data[0x2000] != 233 or data[0x200c:0x200e] != b"\x17\0"
                or data[end:end+2] != b"\xeb\xeb"):
            raise ValueError("Invalid recovery headers")
        for i, row in enumerate(layout):
            if struct.unpack_from("<HBBII", data, 0x8000 + i * 32) != (0x50aa, *row):
                raise ValueError("Unexpected partition layout")
        app = data[0x20000:]
        if entry.get("product"):
            if image["segments"][-1]["size"] != len(app) or app[-4096:-4094] != b"\xe7\x02":
                raise ValueError("Missing complete signed recovery app")
    else:
        raise ValueError("Unknown image mode")
    if (app[:1] != b"\xe9" or app[12:14] != b"\x17\0"
            or app[48:80].split(b"\0")[0] != version.encode()):
        raise ValueError("ESP32-C5 application version or board mismatch")


def official_index_key(path):
    pinned = ROOT / "index-public.pem"
    if path == pinned:
        return True

    def der(key):
        return subprocess.check_output(["openssl", "pkey", "-pubin", "-in", key, "-outform", "DER"])

    return der(path) == der(pinned)


def verify(folder, public, tag):
    subprocess.run(["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", public,
                    "-in", folder / INDEX, "-sigfile", folder / SIG], check=True)
    if json.loads((folder / INDEX).read_bytes()).get("schema") != 3:
        raise ValueError("Expected an LPFW release index (schema 3)")
    import lpfw
    return lpfw.verify(folder, public, tag)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="action", required=True)
    preview = sub.add_parser("preview")
    preview.add_argument("output", type=Path)
    check = sub.add_parser("verify")
    check.add_argument("folder", type=Path)
    check.add_argument("--tag", required=True)
    check.add_argument("--public", type=Path, required=True)
    options = cli.parse_args()
    if options.action == "preview":
        options.output.write_bytes(json.dumps(catalog()).encode())
    else:
        verify(options.folder, options.public, options.tag)
