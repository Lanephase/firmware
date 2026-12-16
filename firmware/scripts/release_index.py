"""Offline release packaging and independent verification. Never creates a release."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import subprocess
import struct

import profile_signing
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
        if not png.startswith(b"\x89PNG\r\n\x1a\n") or len(png) > 160000:
            raise ValueError("Invalid board illustration")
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
    prefix = image["mode"].partition("-")[0]
    if prefix in ("lab", "open") or image["mode"] == "ota":
        board_contract.require_profile(image["board"], {"open": "community", "lab": "lab"}.get(prefix, "production"))
    label = (prefix + ":" if prefix in ("open", "lab") else "") + image["board"]
    version += "@" + hashlib.sha256(label.encode()).hexdigest()[:12]
    if (image["chip"] != "esp32c5" or len(data) != image["size"]
            or hashlib.sha256(data).hexdigest() != image["sha256"]):
        raise ValueError("Invalid image digest or target")
    if image["mode"] in ("ota", "open-ota", "lab-ota"):
        if not 8192 <= len(data) <= slot or len(data) % 4096 or data[-4096:-4094] != b"\xe7\x02":
            raise ValueError("Expected signed OTA image")
        # ESP-IDF trusts the first RSA block on an owner-flashable board.
        # espsecure accepts a match in any block, so exclude multi-key inputs here.
        if image["mode"] in ("open-ota", "lab-ota") and data[-4096+1216:] != b"\xff" * (4096-1216):
            raise ValueError("Signed-open OTA requires exactly one RSA signature in block zero")
        app = data
    elif image["mode"] in ("recovery", "open-recovery", "lab-recovery"):
        if [s["offset"] for s in image["segments"]] != list(LIMITS):
            raise ValueError("Unexpected flash offsets")
        for segment in image["segments"]:
            start, size = segment["offset"], segment["size"]
            if not 0 < size <= min(len(data), LIMITS[start] or 0x20000 + slot) - start or (start == 65536 and size != 8192):
                raise ValueError("Unexpected flash size")
        layout = [(1, 1, 0xf000, 0x1000), (1, 0, 0x10000, 8192),
                  (0, 16, 0x20000, slot), (0, 17, 0x20000 + slot, slot),
                  (1, 2, 0x20000 + 2 * slot, 0x20000)]
        if len(data) > 0x20000 + slot:
            raise ValueError("Recovery image exceeds first application slot")
        if (image["segments"][0]["size"] < 24 or image["segments"][1]["size"] < 192
                or image["segments"][3]["size"] < 80
                or data[0x2000] != 233 or data[0x200c:0x200e] != b"\x17\0"
                or data[0x80a0:0x80a2] != b"\xeb\xeb"):
            raise ValueError("Invalid recovery headers")
        for i, row in enumerate(layout):
            if struct.unpack_from("<HBBII", data, 0x8000 + i * 32) != (0x50aa, *row):
                raise ValueError("Unexpected partition layout")
        app = data[0x20000:]
        if image["mode"] in ("open-recovery", "lab-recovery"):
            if image["segments"][-1]["size"] != len(app) or app[-4096:-4094] != b"\xe7\x02":
                raise ValueError("Missing complete signed recovery app")
    else:
        raise ValueError("Unknown image mode")
    if (app[:1] != b"\xe9" or app[12:14] != b"\x17\0"
            or app[48:80].split(b"\0")[0] != version.encode()):
        raise ValueError("ESP32-C5 application version or board mismatch")


def asset(name):
    if not re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9._-]{0,180}\.bin", name):
        raise ValueError("Invalid asset name")
    return name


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
    index = json.loads((folder / INDEX).read_bytes())
    if index.get("schema") == 3:
        import lpfw
        return lpfw.verify(folder, public, tag)
    if not TAG.fullmatch(tag) or index["tag"] != tag or index["schema"] != 2 or not index["images"]:
        raise ValueError("Wrong release identity")
    expected = {INDEX, SIG}
    ids = {i["board"] for i in index["images"]}
    if index["boards"] != [b for b in catalog() if b["id"] in ids] or len(ids) != len(index["boards"]):
        raise ValueError("Unexpected board set")
    for image in index["images"]:
        name = asset(image["file"])
        if name in expected:
            raise ValueError("Duplicate image")
        expected.add(name)
        validate(image, (folder / name).read_bytes(), tag[1:])
    if official_index_key(public):
        verify_signers(index, folder)
    for board in ids:
        modes = {i["mode"]: i for i in index["images"] if i["board"] == board}
        if len(modes) != sum(i["board"] == board for i in index["images"]):
            raise ValueError("Duplicate board image mode")
        if "open-ota" in modes or "open-recovery" in modes:
            if not {"open-ota", "open-recovery"} <= modes.keys():
                raise ValueError("Open OTA requires its signed initial installation")
            initial = (folder / modes["open-recovery"]["file"]).read_bytes()
            if initial[0x20000:] != (folder / modes["open-ota"]["file"]).read_bytes():
                raise ValueError("Open OTA and initial installation differ")
    if any(p.is_symlink() for p in folder.iterdir()) or {p.name for p in folder.iterdir()} != expected:
        raise ValueError("Unexpected files in release directory")


def verify_signers(index, folder):
    for image in index["images"]:
        for profile, mode in profile_signing.PROFILES.items():
            if image["mode"] == mode:
                profile_signing.verify_app(profile, folder / image["file"])


def package(args):
    manifest = json.loads((args.source / "firmware-manifest.json").read_bytes())
    tag = "v" + manifest["version"]
    if not TAG.fullmatch(tag) or manifest["schema"] != 1:
        raise ValueError("Use a stable release version")
    boards = [b for b in catalog() if b["id"] in args.board]
    if len(boards) != len(args.board):
        raise ValueError("Unknown or duplicate board")
    images = []
    args.out.mkdir(exist_ok=False)
    for board in args.board:
        if official_index_key(args.public):
            from build_images import require_release_board
            require_release_board(board)
        jobs = [i for i in manifest["images"] if i["board"] == board]
        if not jobs:
            raise ValueError("Missing recovery image")
        if args.open_ota:
            path = args.open_ota / (board + ".bin")
            subprocess.run(["espsecure", "verify-signature", "--version", "2",
                            "--keyfile", args.open_ota_public, path], check=True)
            signed = path.read_bytes()
            ota_name = f"lanephase-{board}-{tag}-open-ota.bin"
            ota = dict(board=board, chip="esp32c5", mode="open-ota", file=ota_name,
                       size=len(signed), sha256=hashlib.sha256(signed).hexdigest())
            validate(ota, signed, tag[1:])
            with (args.out / ota_name).open("xb") as target:
                target.write(signed)
            images.append(ota)
        for job in jobs:
            name = asset(job["file"])
            data = (args.source / name).read_bytes()
            image = dict(job, mode="recovery")
            if args.open_ota:
                app = data[0x20000:]
                padded = app + b"\xff" * (-len(app) % 4096)
                if (len(jobs) != 1 or len(data) != job["size"]
                        or hashlib.sha256(data).hexdigest() != job["sha256"]
                        or signed[:-4096] != padded):
                    raise ValueError("Signed application differs from open board build")
                data = data[:0x20000] + signed
                image.update(mode="open-recovery", size=len(data), sha256=hashlib.sha256(data).hexdigest())
                image["segments"][-1]["size"] = len(signed)
            validate(image, data, tag[1:])
            with (args.out / name).open("xb") as target:
                target.write(data)
            images.append(image)
        if args.ota:
            path = args.ota / (board + ".bin")
            subprocess.run(["espsecure", "verify-signature", "--version", "2",
                            "--keyfile", args.ota_public, path], check=True)
            data = path.read_bytes()
            name = f"lanephase-{board}-{tag}-ota.bin"
            image = dict(board=board, chip="esp32c5", mode="ota", file=name,
                         size=len(data), sha256=hashlib.sha256(data).hexdigest())
            validate(image, data, tag[1:])
            with (args.out / name).open("xb") as target:
                target.write(data)
            images.append(image)
    index = dict(schema=2, tag=tag, boards=boards, images=images)
    (args.out / INDEX).write_bytes(json.dumps(index, sort_keys=True).encode())
    if official_index_key(args.public):
        verify_signers(index, args.out)
    if args.fnox:
        (args.out / SIG).write_bytes(profile_signing.sign_index(args.out / INDEX))
    else:
        subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", args.private,
                        "-in", args.out / INDEX, "-out", args.out / SIG], check=True)
    verify(args.out, args.public, tag)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="action", required=True)
    preview = sub.add_parser("preview")
    preview.add_argument("output", type=Path)
    pack = sub.add_parser("package")
    signer = pack.add_mutually_exclusive_group(required=True)
    signer.add_argument("--private", type=Path)
    signer.add_argument("--fnox", action="store_true", help="Use pinned Lanephase keys on a trusted host")
    pack.add_argument("--public", type=Path)
    for key in ["source", "out", "ota", "ota-public"]:
        pack.add_argument("--" + key, type=Path, required=not key.startswith("ota"))
    pack.add_argument("--open-ota", type=Path)
    pack.add_argument("--open-ota-public", type=Path)
    pack.add_argument("--board", action="append", required=True)
    check = sub.add_parser("verify")
    check.add_argument("folder", type=Path)
    check.add_argument("--tag", required=True)
    check.add_argument("--public", type=Path, required=True)
    options = cli.parse_args()
    if options.action == "preview":
        options.output.write_bytes(json.dumps(catalog()).encode())
    elif options.action == "verify":
        verify(options.folder, options.public, options.tag)
    else:
        if options.fnox:
            if any([options.public, options.open_ota_public, options.ota_public]):
                cli.error("--fnox uses the repository public keys")
            options.public = ROOT / "index-public.pem"
            if options.open_ota:
                options.open_ota_public = profile_signing.public("community")
            if options.ota:
                options.ota_public = profile_signing.public("production")
        elif not options.public:
            cli.error("--private requires --public")
        if bool(options.ota) != bool(options.ota_public):
            cli.error("--ota and --ota-public must be supplied together")
        if bool(options.open_ota) != bool(options.open_ota_public):
            cli.error("--open-ota and --open-ota-public must be supplied together")
        package(options)
