#!/usr/bin/env python3
"""Build every (firmware, board) image listed in images.json for a release.

Usage: build_images.py --version 2.72.0 --out DIR
Writes merged images plus firmware-manifest.json into DIR. Run inside the
firmware toolchain (idf.py, esptool and cargo on PATH), from any directory.
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_FIRMWARE = "lanephase"
MANIFEST_NAME = "firmware-manifest.json"
SCHEMA = 1


def image_file_name(firmware, board, version):
    """Include the board in every distributable firmware filename."""
    parts = [] if firmware == DEFAULT_FIRMWARE else [firmware]
    return "-".join(["lanephase-firmware", *parts, board]) + f"-v{version}.bin"


def release_boards(catalog):
    """Missing or nonboolean switches cannot authorize publication."""
    return {entry["id"] for entry in catalog["boards"] if entry.get("releaseEnabled") is True}


def require_release_board(board):
    if board not in release_boards(json.loads((ROOT / "images.json").read_bytes())):
        raise ValueError(f"Release disabled for {board}")


def plan(catalog, version):
    """Expands the catalog into build jobs and checks it refers only to known boards."""
    boards = {b["id"]: b for b in catalog["boards"]}
    if len(boards) != len(catalog["boards"]):
        raise SystemExit("Duplicate board IDs in images.json")
    jobs = []
    for firmware in catalog["firmwares"]:
        for board_id in firmware["boards"]:
            if board_id not in boards:
                raise SystemExit(f"{firmware['id']} lists unknown board {board_id}")
            jobs.append({"firmware": firmware, "board": boards[board_id],
                         "file": image_file_name(firmware["id"], board_id, version)})
    names = [job["file"] for job in jobs]
    if len(set(names)) != len(names):
        raise SystemExit("Duplicate image file names in images.json")
    return jobs


def fragments(job):
    result = [ROOT / "boards" / f"{job['board']['id']}.defaults"]
    if job["firmware"].get("sdkconfig"):
        result.append(ROOT / job["firmware"]["sdkconfig"])
    return result


def expected_settings(files):
    """Every non-empty fragment line must show up verbatim in the generated sdkconfig."""
    lines = []
    for path in files:
        for line in path.read_text().splitlines():
            line = line.strip()
            if line.startswith("CONFIG_") or line.startswith("# CONFIG_"):
                lines.append(line)
    return lines


def check_sdkconfig(sdkconfig, files):
    actual = set(sdkconfig.read_text().splitlines())
    if {"CONFIG_LP_CCA_PROBE=y", "CONFIG_LP_CCA_CALIBRATED=y"} & actual:
        raise SystemExit(f"{sdkconfig} contains experimental CCA instrumentation")
    missing = [line for line in expected_settings(files) if line not in actual]
    if missing:
        raise SystemExit(f"{sdkconfig} ignored board settings: {missing}")


def build(job, out, open_ota=False, lab=False):
    board, firmware = job["board"]["id"], job["firmware"]["id"]
    job["build_suffix"] = "-lab" if lab else "-open-ota" if open_ota else ""
    build_dir = ROOT / (f"build-release-{firmware}-{board}" + job["build_suffix"])
    subprocess.run(["rm", "-rf", str(build_dir)], check=True)
    defaults = ["sdkconfig.defaults"] + [str(f.relative_to(ROOT)) for f in fragments(job)]
    extra = []
    if open_ota:
        defaults.append("variants/lab.defaults" if lab else "variants/open-ota.defaults")
        extra = ["-D", f"LP_OPEN_BOARD={board}"]
        if lab:
            extra += ["-D", f"LP_LAB_BOARD={board}"]
    subprocess.run(["idf.py", *extra, "-B", str(build_dir), "-D", "IDF_TARGET=esp32c5",
                    "-D", f"SDKCONFIG={build_dir}/sdkconfig",
                    "-D", f"SDKCONFIG_DEFAULTS={';'.join(defaults)}", "build"],
                   cwd=ROOT, check=True)
    check_sdkconfig(build_dir / "sdkconfig", fragments(job))
    merge(job, out, build_dir, open_ota, lab)


def merge(job, out, build_dir, open_ota, lab=False):
    if open_ota:
        check_sdkconfig(build_dir / "sdkconfig", [ROOT / ("variants/lab.defaults" if lab else "variants/open-ota.defaults")])
        actual = set((build_dir / "sdkconfig").read_text().splitlines())
        required = {"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y", "CONFIG_LP_AUTO_PAIR_UNOWNED=y",
                    "# CONFIG_SECURE_FLASH_ENC_ENABLED is not set", "CONFIG_SECURE_SIGNED_ON_UPDATE=y"}
        if not required <= actual:
            raise SystemExit(f"Invalid signed-open configuration: {sorted(required - actual)}")
        app = (build_dir / "lanephase-firmware.bin").read_bytes()
        (out / (job["board"]["id"] + ".unsigned.bin")).write_bytes(app)
    target = out / job["file"]
    subprocess.run(["esptool", "--chip", "esp32c5", "merge-bin", "--format", "raw",
                    "-o", str(target), "@flash_args"], cwd=build_dir, check=True)
    if not target.is_file() or target.stat().st_size == 0:
        raise SystemExit(f"{target} was not generated")


def manifest(catalog, jobs, out, version):
    images = []
    for job in jobs:
        data = (out / job["file"]).read_bytes()
        board, firmware = job["board"]["id"], job["firmware"]["id"]
        build_dir = ROOT / (f"build-release-{firmware}-{board}" + job.get("build_suffix", ""))
        args = json.loads((build_dir / "flasher_args.json").read_text())
        segments = []
        for offset, path in args["flash_files"].items():
            start = int(offset, 0)
            size = (build_dir / path).stat().st_size
            if size == 0 or start + size > len(data):
                raise SystemExit(f"Invalid flash segment for {job['file']}: {path}")
            segments.append({"offset": start, "size": size})
        segments.sort(key=lambda segment: segment["offset"])
        images.append({
            "firmware": job["firmware"]["id"], "name": job["firmware"]["name"],
            "description": job["firmware"]["description"], "board": job["board"]["id"],
            "chip": "esp32c5", "file": job["file"], "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
            "segments": segments,
        })
    used = {image["board"] for image in images}
    return {"schema": SCHEMA, "version": version,
            "boards": [b for b in catalog["boards"] if b["id"] in used],
            "images": images}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ci-all-boards", action="store_true",
                        help="Compile unqualified inputs for CI only. Signing and release gates still apply.")
    parser.add_argument("--version", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--open-ota", action="store_true", help="Build software-verified signed OTA inputs")
    parser.add_argument("--lab", action="store_true", help="Build signed Lab inputs for an eligible board")
    parser.add_argument("--board", help="Build one catalog board (default: all)")
    args = parser.parse_args()
    if args.lab and (args.open_ota or not args.board):
        parser.error("--lab requires one board and excludes --open-ota")
    catalog = json.loads((ROOT / "images.json").read_text())
    jobs = plan(catalog, args.version)
    if not args.ci_all_boards:
        eligible = release_boards(catalog)
        jobs = [job for job in jobs if job["board"]["id"] in eligible]
        if not jobs:
            parser.error("No boards enabled for release")
    if args.open_ota or args.lab:
        channel = "lab" if args.lab else "community"
        jobs = [j for j in jobs if channel in j["board"]["contract"]["profiles"]]
        if not jobs:
            parser.error("No compatible boards")
    args.out.mkdir(parents=True, exist_ok=True)
    if args.board:
        jobs = [job for job in jobs if job["board"]["id"] == args.board]
        if not jobs:
            parser.error("Unknown board or missing firmware profile")
    out = args.out.resolve()
    for job in jobs:
        print(f"Building {job['file']}", flush=True)
        build(job, out, args.open_ota or args.lab, args.lab)
    (out / MANIFEST_NAME).write_text(
        json.dumps(manifest(catalog, jobs, out, args.version), indent=2) + "\n")
    print(f"Wrote {len(jobs)} images and {MANIFEST_NAME} to {out}")


if __name__ == "__main__":
    sys.exit(main())
