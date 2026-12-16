"""Offline packaging. One immutable ZIP_STORED per board, channel and version."""
import argparse
import base64
import hashlib
import io
import json
import re
from pathlib import Path
import subprocess
import tempfile
import zipfile

from build_images import require_release_board
import profile_signing as signing
import release_index as release

PARTS = ("bootloader.bin", "partition-table.bin", "ota-data.bin", "firmware.bin")
MAX = 10 * 1024 * 1024


def digest(data):
    return hashlib.sha256(data).hexdigest()


def encode(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode()


def archive(files):
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w", allowZip64=False) as z:
        for name, data in files.items():
            z.writestr(zipfile.ZipInfo(name), data)
    return stream.getvalue()


def signature(data, private):
    with tempfile.TemporaryDirectory() as work:
        source = Path(work)/"message"
        source.write_bytes(data)
        if private:
            return subprocess.check_output(["openssl", "pkeyutl", "-sign", "-rawin",
                                            "-inkey", private, "-in", source])
        return signing.sign_index(source)


def authenticate(data, sig, public):
    with tempfile.TemporaryDirectory() as work:
        source, proof = Path(work)/"message", Path(work)/"signature"
        source.write_bytes(data)
        proof.write_bytes(sig)
        subprocess.run(["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey",
                        public, "-in", source, "-sigfile", proof], check=True)


def check_rsa(profile, data, key):
    with tempfile.TemporaryDirectory() as tmp:
        app = Path(tmp)/"firmware.bin"
        app.write_bytes(data)
        subprocess.run(["espsecure", "verify-signature", "--version", "2",
                        "--keyfile", key, app], check=True)


def contents(board, tag, profile, files):
    mode = signing.PROFILES[profile]
    app = files["firmware.bin"]
    images = []
    def add(kind, data, segments=None):
        image = dict(board=board["id"], chip="esp32c5", mode=kind, file=kind+".bin",
                     size=len(data), sha256=digest(data))
        if segments:
            image["segments"] = segments
        release.validate(image, data, tag[1:])
        images.append(image)
    add(mode, app)
    if profile != "production":
        combined = bytearray(b"\xff" * (0x20000 + len(app)))
        segments = []
        for offset, name in zip(release.LIMITS, PARTS):
            data = files[name]
            combined[offset:offset+len(data)] = data
            segments.append(dict(offset=offset, size=len(data)))
        add(mode.replace("-ota", "-recovery"), combined, segments)
    return dict(schema=3, packageVersion=1, tag=tag, profile=profile, boards=[board], images=images,
                minimumAppVersion=board["contract"]["minimumAppVersion"],
                protocolMajor=board["contract"]["protocolMajor"], capabilities=["receive", "signedOTA"] +
                (["lab"] if profile == "lab" else []),
                files={k: dict(size=len(v), sha256=digest(v)) for k, v in files.items()})


def pack(board, tag, profile, build, app, private=None, key=None):
    raw = (build/"lanephase-firmware.bin").read_bytes()
    signing.validate_input(profile, board["id"], tag[1:], raw,
                           set((build/"sdkconfig").read_text().splitlines()))
    if app[:-4096] != raw + b"\xff" * (-len(raw) % 4096):
        raise ValueError("Signed image does not match the build")
    check_rsa(profile, app, key or signing.public(profile))
    files = {"board.png": base64.b64decode(board["png"])}
    if profile != "production":
        flash = json.loads((build/"flasher_args.json").read_bytes())["flash_files"]
        paths = {int(offset, 0): build/name for offset, name in flash.items()}
        if set(paths) != set(release.LIMITS) or paths[0x20000].read_bytes() != raw:
            raise ValueError("Unexpected installation layout")
        for offset, name in zip(release.LIMITS, PARTS[:3]):
            files[name] = paths[offset].read_bytes()
    files["firmware.bin"] = app
    manifest = contents(board, tag, profile, files)
    data = encode(manifest)
    return manifest, archive({"manifest.json": data, "manifest.sig": signature(data, private), **files})


def entries(manifest, package):
    board = manifest["boards"][0]["id"]
    name = f"lanephase-{board}-{manifest['profile']}-{manifest['tag']}.lpfw"
    return [dict(image, file=name+"."+image["mode"]+".bin", package=name,
                 packageSize=len(package), packageSHA256=digest(package)) for image in manifest["images"]]


def verify(folder, public, tag, keys=None):
    raw = (folder/release.INDEX).read_bytes()
    authenticate(raw, (folder/release.SIG).read_bytes(), public)
    index = json.loads(raw)
    if not release.TAG.fullmatch(tag) or index["tag"] != tag or index["schema"] != 3:
        raise ValueError("Wrong release identity")
    boards = {b["id"]: b for b in release.catalog()}
    expected = {release.INDEX, release.SIG}
    images = []
    for name in dict.fromkeys(i["package"] for i in index["images"]):
        if not re.fullmatch(r"lanephase-[a-z0-9-]+-v[0-9]+\.[0-9]+\.[0-9]+\.lpfw", name):
            raise ValueError("Invalid asset name")
        expected.add(name)
        data = (folder/name).read_bytes()
        if len(data) > MAX:
            raise ValueError("Package too large")
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            if any(i.compress_type or i.file_size > MAX for i in z.infolist()) or len(z.infolist()) > 7:
                raise ValueError("Invalid ZIP")
            files = {i.filename: z.read(i) for i in z.infolist()}
        if archive(files) != data:
            raise ValueError("Noncanonical ZIP")
        payload = files.pop("manifest.json")
        authenticate(payload, files.pop("manifest.sig"), public)
        m = json.loads(payload)
        b = boards[m["boards"][0]["id"]]
        profile = m["profile"]
        if list(files) != ["board.png", *(PARTS if profile != "production" else PARTS[-1:])]:
            raise ValueError("Invalid components")
        if files["board.png"] != base64.b64decode(b["png"]) or m != contents(b, tag, profile, files):
            raise ValueError("Invalid package contents")
        check_rsa(profile, files["firmware.bin"], keys[profile] if keys else signing.public(profile))
        images.extend(entries(m, data))
    ids = {i["board"] for i in images}
    if release.official_index_key(public):
        for board_id in ids:
            require_release_board(board_id)
    if not images or images != index["images"] or index["boards"] != [b for b in boards.values() if b["id"] in ids]:
        raise ValueError("Index and package disagree")
    if any(p.is_symlink() for p in folder.iterdir()) or {p.name for p in folder.iterdir()} != expected:
        raise ValueError("Unexpected release files")


def create(tag, jobs, out, private=None, keys=None):
    if not release.TAG.fullmatch(tag):
        raise ValueError("Expected a stable tag")
    boards = release.catalog()
    images = []
    out.mkdir(exist_ok=False)
    if not private:
        for board_id, *_ in jobs:
            require_release_board(board_id)
    for board_id, profile, build, path in jobs:
        board = next(b for b in boards if b["id"] == board_id)
        m, data = pack(board, tag, profile, Path(build), Path(path).read_bytes(), private,
                       keys[profile] if keys else None)
        pair = entries(m, data)
        with (out/pair[0]["package"]).open("xb") as target:
            target.write(data)
        images.extend(pair)
    ids = {i["board"] for i in images}
    index = encode(dict(schema=3, tag=tag, boards=[b for b in boards if b["id"] in ids], images=images))
    (out/release.INDEX).write_bytes(index)
    (out/release.SIG).write_bytes(signature(index, private))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--tag", required=True)
    cli.add_argument("--out", required=True, type=Path)
    cli.add_argument("--image", nargs=4, action="append", required=True,
                     metavar=("BOARD", "PROFILE", "BUILD", "SIGNED_APP"))
    opts = cli.parse_args()
    create(opts.tag, opts.image, opts.out)
    verify(opts.out, release.ROOT/"index-public.pem", opts.tag)
