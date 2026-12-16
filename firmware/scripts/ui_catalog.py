"""Compile complete receiver translations into read-only firmware tables."""

import argparse
import json
from pathlib import Path
import re

UI = Path(__file__).resolve().parents[1] / "main/ui"
SCREENS = {
    "READY": ("AMBER", "heading title body"),
    "WAITING": ("MUTED", "heading title body"),
    "PAIRING": ("AMBER", "heading"),
    "SECURING": ("AMBER", "heading title body"),
    "CONNECTED": ("MINT", "heading caption"),
    "EXPIRED": ("AMBER", "heading title body"),
    "FAILED": ("RED", "heading title body"),
    "USB_REQUIRED": ("AMBER", "heading title body"),
    "USB_OPEN": ("AMBER", "heading title body"),
    "ERROR": ("RED", "heading title body"),
    "INFO": ("MUTED", "heading"),
    "RECEIVING": ("MUTED", "heading caption"),
    "VERIFYING": ("MUTED", "heading title body"),
    "STAGED": ("MINT", "heading title body"),
    "BOOTING": ("MUTED", "heading title body"),
    "REJECTED": ("RED", "heading title body"),
    "INTERRUPTED": ("MUTED", "heading title body"),
    "ROLLBACK": ("RED", "heading title"),
}
ACTIONS = "info back pair cancel_pair restart".split()
LABELS = ("compare yes no prompt firmware board pair keep_on boot select_device passcode "
          "reception duration rx rate no_radio").split()
MENU_FIELDS = {
    "menu.title": "menu_title",
    "menu.brightness": "menu_brightness",
    "menu.confirm": "menu_confirm", "menu.cancel": "menu_cancel",
    "menu.sync": "menu_sync", "menu.on": "menu_on", "menu.off": "menu_off",
    "menu.always_on": "menu_always_on",
    "menu.never": "menu_never", "menu.seconds": "menu_seconds",
    "menu.dim": "menu_dim", "menu.sleep": "menu_sleep",
    "menu.status": "menu_status", "menu.connected": "menu_connected",
    "menu.disconnected": "menu_disconnected", "menu.ready": "menu_ready",
    "menu.waiting": "menu_waiting", "menu.pairing": "menu_pairing",
    "menu.error": "menu_error", "menu.forget": "menu_forget",
    "menu.restart": "menu_restart", "menu.factory_reset": "menu_factory_reset",
    "menu.confirm_forget": "menu_confirm_forget",
    "menu.confirm_restart": "menu_confirm_restart",
    "menu.confirm_factory_reset": "menu_confirm_factory_reset",
    "menu.update_ready": "menu_update_ready",
    "menu.update_receiving": "menu_update_receiving",
    "menu.update_verifying": "menu_update_verifying",
    "menu.update_staged": "menu_update_staged",
    "menu.update_rejected": "menu_update_rejected",
    "menu.update_interrupted": "menu_update_interrupted",
    "menu.update_rollback": "menu_update_rollback",
}
MENU_ITEMS = "overview radio bluetooth display language system firmware".split()
MENU_FAMILIES = "cam denm mapem spatem ivim other".split()
MENU_FIELDS.update({f"menu.{key}": f"menu_items[{index}]"
                    for index, key in enumerate(MENU_ITEMS)})
MENU_FIELDS.update({f"radio.{key}": f"menu_families[{index}]"
                    for index, key in enumerate(MENU_FAMILIES)})
KEYS = LABELS + ["action." + k for k in ACTIONS] + [
    screen.lower() + "." + field
    for screen, (_, fields) in SCREENS.items() for field in fields.split()
] + list(MENU_FIELDS)


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate key {key}")
        result[key] = value
    return result


def font_widths():
    # Pixel advances without pair kerning, at native 240 x 280 resolution.
    widths = {}
    for size, ascii_widths in json.loads((UI / "fonts/advances.json").read_text()).items():
        font = (UI / "fonts" / f"lp_{size}.c").read_text(encoding="utf-8")
        codes = re.findall(r"/\* U\+([A-Fa-f0-9]+)", font)
        advances = re.findall(r"\.adv_w = (\d+)", font)[1:]
        table = dict(zip(map(chr, range(32, 127)), ascii_widths))
        table.update({chr(int(c, 16)): (int(w) + 8) // 16 for c, w in zip(codes, advances)})
        widths[int(size)] = table
    return widths


def check_width(tag, key, text, widths):
    limits = {
        "prompt": (24, 216), "boot": (16, 216), "keep_on": (16, 216),
        "firmware": (14, 78), "board": (14, 60), "rx": (14, 78),
        "compare": (20, 216), "yes": (20, 196), "no": (20, 196),
        "passcode": (14, 87), "select_device": (16, 125),
        "reception": (12, 192), "duration": (12, 192), "no_radio": (20, 192),
        "heading": (24, 216), "title": (16, 192), "body": (14, 192), "caption": (16, 216),
    }
    menu_limits = {
        "menu.title": (14, 153), "menu.brightness": (14, 130),
        "menu.confirm": (14, 196), "menu.cancel": (14, 196), "menu.sync": (14, 196),
        "menu.always_on": (14, 196),
        "menu.on": (14, 196), "menu.off": (14, 196), "menu.never": (16, 128),
        "menu.seconds": (12, 48), "menu.dim": (14, 130), "menu.sleep": (14, 130),
        "menu.status": (12, 192), "menu.connected": (16, 192),
        "menu.disconnected": (16, 192), "menu.ready": (16, 192), "menu.waiting": (16, 192),
        "menu.pairing": (16, 192), "menu.error": (14, 192), "menu.forget": (14, 196),
        "menu.restart": (14, 196), "menu.factory_reset": (14, 196),
        "menu.confirm_forget": (16, 192), "menu.confirm_restart": (16, 192),
        "menu.confirm_factory_reset": (16, 192), "menu.update_ready": (14, 192),
        "menu.update_receiving": (14, 192), "menu.update_verifying": (14, 192),
        "menu.update_staged": (14, 192), "menu.update_rejected": (14, 192),
        "menu.update_interrupted": (14, 192), "menu.update_rollback": (14, 192),
        "menu.overview": (14, 196), "menu.radio": (14, 196), "menu.bluetooth": (14, 196),
        "menu.display": (14, 196), "menu.language": (14, 196), "menu.system": (14, 196),
        "menu.firmware": (14, 196), "radio.cam": (14, 120), "radio.denm": (14, 120),
        "radio.mapem": (14, 120), "radio.spatem": (14, 120), "radio.ivim": (14, 120),
        "radio.other": (14, 120),
    }
    sizes = [menu_limits.get(key, limits.get(key.split(".")[-1], (20, 216)))]
    # Fixed-width fields on the 172 x 320 LCD. Other labels can shrink or wrap.
    compact = {
        "name": (20, 148), "prompt": (20, 148), "yes": (12, 87), "no": (12, 110),
        "action.back": (12, 110), "pair": (12, 110),
        "action.cancel_pair": (12, 110), "menu.title": (12, 110),
        "no_radio": (16, 152), "reception": (12, 152), "duration": (12, 152),
    }
    if key == "action.restart":
        # The restart hint has two rows beside the long-press key.
        lines = 1
        used = 0
        for word in text.split():
            width = sum(widths[12][c] for c in word)
            if used and used + widths[12][" "] + width > 87:
                lines += 1
                used = 0
            used += width + (widths[12][" "] if used else 0)
            if lines > 2 or used > 87:
                raise ValueError(f"{tag}.{key}: exceeds two 87px lines")
    if key in compact:
        sizes.append(compact[key])
    if key.startswith("radio."):
        sizes.append((12, 66))
    if key == "rate":
        sizes = [(14, 110), (20, 192), (16, 152)]
    for size, limit in sizes:
        if key == "rate":
            prefix = max("0123456789", key=widths[size].get) * (4 if size == 14 else 6) + " "
        else:
            prefix = ""
        for line in text.split("\n"):
            width = sum(widths[size][char] for char in prefix + line)
            if width > limit:
                raise ValueError(f"{tag}.{key}: {width}px exceeds {limit}px for {line!r}")


def read_catalog(directory):
    widths = font_widths()
    allowed = set.intersection(*(set(table) for table in widths.values())) | {"\n"}
    ids = {}
    for path in sorted(directory.glob("*.json")):
        tag = path.stem
        data = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
        if not re.fullmatch("[a-z]{2}", tag) or set(data) != {"id", "name", "strings"}:
            raise ValueError(f"{path}: expected xx.json containing id, name and strings")
        number = data["id"]
        if type(number) is not int or not 1 <= number <= 255 or number in ids:
            raise ValueError(f"{tag}: duplicate or invalid NVS id {number}")
        strings = data["strings"]
        if not isinstance(strings, dict):
            raise ValueError(f"{tag}: expected strings object")
        if set(strings) != set(KEYS):
            raise ValueError(f"{tag}: check translation keys {set(KEYS) ^ set(strings or {})}")
        for key, value in dict(strings, name=data["name"]).items():
            multiline = key.endswith(".body") or key == "select_device" or key.startswith("menu.confirm_") or (
                key.endswith(".heading") and key.split(".")[0] not in
                ("connected", "pairing", "info", "receiving"))
            max_breaks = 2 if key == "menu.confirm_factory_reset" else int(multiline)
            if (not isinstance(value, str) or value.count("\n") > max_breaks
                    or any(not line or line != line.strip() for line in value.split("\n"))):
                raise ValueError(f"{tag}.{key}: empty text, extra whitespace or invalid line break")
            if set(value) - allowed:
                raise ValueError(f"{tag}.{key}: missing glyphs {set(value) - allowed}, see fonts/README.md")
            check_width(tag, key, value, widths)
            if key == "rate" and len(value.encode()) > 24:
                raise ValueError(f"{tag}.rate: exceeds display buffer")
        for state in ("on", "off"):
            check_width(tag, "menu.sync", strings["menu.sync"] + ": " + strings[f"menu.{state}"], widths)
        ids[number] = (tag, data)
    if any(n not in ids or ids[n][0] != tag for n, tag in [(1, "en"), (2, "de")]):
        raise ValueError("Keep the existing NVS identifiers en=1 and de=2")
    return [ids[n] for n in sorted(ids)]


def quote(text):
    return json.dumps(text, ensure_ascii=False).replace("?", r"\?")


def render(data):
    strings = data["strings"]
    lines = ["    {"]
    lines.extend(f"        .{k} = {quote(strings[k])}," for k in LABELS)
    for key, field in MENU_FIELDS.items():
        lines.append(f"        .{field} = {quote(strings[key])},")
    for action in ACTIONS:
        lines.append(f'        .actions[LP_ACTION_{action.upper()}] = {quote(strings["action." + action])},')
    for screen, (color, fields) in SCREENS.items():
        values = [f'.{field} = {quote(strings[screen.lower() + "." + field])}' for field in fields.split()]
        for target in ([screen, "NO_DATA"] if screen == "CONNECTED" else [screen]):
            lines.append(f"        .views[LP_SCREEN_{target}] = {{ .color = {color}, " + ", ".join(values) + " },")
    return "\n".join(lines) + "\n    },\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--new", metavar="xx")
    parser.add_argument("--name")
    args = parser.parse_args()
    directory = UI / "locales"
    try:
        if args.new and re.fullmatch("[a-z]{2}", args.new) and (directory / f"{args.new}.json").exists():
            parser.error(f"Catalog already exists for {args.new}")
        catalog = read_catalog(directory)
        if args.new:
            if not re.fullmatch("[a-z]{2}", args.new) or not args.name or catalog[-1][1]["id"] == 255:
                parser.error("Use --new xx --name NativeName with a free NVS identifier")
            data = dict(id=catalog[-1][1]["id"] + 1, name=args.name, strings=dict.fromkeys(KEYS, ""))
            with (directory / f"{args.new}.json").open("x", encoding="utf-8") as file:
                file.write(json.dumps(data, ensure_ascii=False, indent=2) + "\n")
        elif args.out:
            args.out.mkdir(exist_ok=True, parents=True)
            rows = "".join(f'    {{ {d["id"]}, "{tag}" }},\n' for tag, d in catalog)
            (args.out / "languages.inc").write_text(rows, encoding="utf-8")
            options = quote("\n".join(d["name"] for _, d in catalog))
            (args.out / "translations.inc").write_text(
                f"static const char language_names[] = {options};\n"
                "static const struct translation translations[] = {\n"
                + "".join(render(d) for _, d in catalog) + "};\n", encoding="utf-8")
        else:
            print(f"Verified {len(KEYS)} strings per locale: " + ", ".join(t for t, _ in catalog))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
