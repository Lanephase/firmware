"""One board contract for native configuration, release index and LPFW."""
import json
from pathlib import Path
import re
import sys
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
METHODS = {"community": ["ble", "usb", "recovery"], "lab": ["ble", "usb", "recovery"],
           "production": ["ble", "usb"]}
# Every board offers the Lab profile. Signing and distribution stay gated by
# releaseEnabled, so this does not publish anything for an unqualified board.


def validate(boards):
    codes, ids = set(), set()
    for b in boards:
        c, s = b["contract"], b["settings"]
        name = b["id"]
        url = urlsplit(b["manufacturerURL"])
        if (not re.fullmatch("[a-z0-9-]{1,64}", name) or name in ids or s["code"] in codes
                or type(s["code"]) is not int or not 1 <= s["code"] <= 255
                or type(s["flags"]) is not int or not 0 <= s["flags"] < 128
                or not s["version"] == c["version"] == c["protocolMajor"] == 1
                or not re.fullmatch(r"(?:0|[1-9]\d*)(?:\.(?:0|[1-9]\d*)){2}", c["minimumAppVersion"])
                or url.scheme != "https" or not url.hostname or url.username or url.password
                or not b["manufacturer"] or not b["hints"]["en"] or not b["name"]
                or b["chip"] != "ESP32-C5" or b["flashMiB"] not in (4, 8, 16)
                or type(b["releaseEnabled"]) is not bool or type(c["developmentCertificates"]) is not bool
                or "lab" not in c["profiles"] or any(k not in METHODS or v != METHODS[k]
                                                     for k, v in c["profiles"].items())):
            raise ValueError(f"Invalid or duplicate board contract: {name}")
        logger = c["logger"]
        if (logger["version"] != 1 or any(type(logger[k]) is not bool for k in ("rtc", "sd"))
                or any(type(logger[k]) is not int for k in ("defaultFileMiB", "maxFileMiB", "defaultFiles", "maxFiles"))
                or not 1 <= logger["defaultFileMiB"] <= logger["maxFileMiB"] <= 16
                or not 1 <= logger["defaultFiles"] <= logger["maxFiles"] <= 64):
            raise ValueError(f"Invalid recorder settings for {name}")
        ids.add(name)
        codes.add(s["code"])
        display = b.get("display")
        if (bool(s["flags"] & 1) != bool(display)
                or bool(s["flags"] & 2) != bool(display and display["touch"])
                or (s["flags"] & 32 and not display)
                or (s["flags"] & 64 and s["flags"] & 35 != 35)
                or bool(display) != ("controls" in c)):
            raise ValueError(f"Inconsistent display contract: {name}")
        if display:
            if min(display["width"], display["height"], display["inches"]) <= 0:
                raise ValueError("Invalid display dimensions")
            for key in ("brightness", "dim", "sleep"):
                values = c["controls"][key]
                if (not values or any(type(v) is not int for v in values)
                        or values != sorted(set(values))
                        or c["controls"]["defaults"][key] not in values
                        or (not 1 <= values[0] <= values[-1] <= 100 if key == "brightness"
                            else values[0] != 0 or values[-1] > 255)):
                    raise ValueError(f"Invalid {key} choices for {name}")
    return boards


def catalog():
    return validate(json.loads((ROOT / "images.json").read_bytes())["boards"])


def require_profile(board, profile):
    for entry in catalog():
        if entry["id"] == board and profile in entry["contract"]["profiles"]:
            return entry
    raise ValueError(f"Unsupported {profile} profile for {board}")


def header(name, path):
    boards = catalog()
    board = next((b for b in boards if b["id"] == name), None)
    if name and not board:
        raise ValueError("Missing board")
    controls = board["contract"].get("controls") if board else None
    lines = ["#pragma once"]
    logger = (board or boards[0])["contract"]["logger"]
    for field in ("rtc", "sd", "defaultFileMiB", "defaultFiles", "maxFileMiB", "maxFiles"):
        lines.append(f"#define LP_LOG_{field.upper()} {int(logger[field])}")
    for key in ("brightness", "dim", "sleep"):
        values = controls[key] if controls else [0]
        default = controls["defaults"][key] if controls else 0
        lines += [f"#define LP_DEFAULT_{key.upper()} {default}",
                  f"#define LP_CHOICES_{key.upper()} {{" + ",".join(map(str, values)) + "}"]
    path.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    if sys.argv[1] == "header":
        header(sys.argv[2], Path(sys.argv[3]))
    else:
        require_profile(sys.argv[1], sys.argv[2])
