"""Validate release state and derive the native build matrix from the catalog."""
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tomllib


def semver(text):
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)", text):
        raise ValueError(f"Expected a stable firmware version, got {text!r}")
    parts = tuple(map(int, text.split(".")))
    if max(parts) > 65535:
        raise ValueError("Version exceeds the receiver descriptor range")
    return parts


def validate_versions(package, locked, manifest, previous):
    if not package == locked == manifest:
        raise ValueError(f"Version mismatch: Cargo.toml={package}, Cargo.lock={locked}, manifest={manifest}")
    if semver(package) < semver(previous):
        raise ValueError(f"Firmware downgrade: {previous} -> {package}")


def documentation(path):
    return path in {"README.md", "CONTRIBUTING.md", "SECURITY.md", "CODE_OF_CONDUCT.md"} or (
        path.startswith("docs/") and PurePosixPath(path).suffix in {".md", ".png"}
    )


def native_required(event, paths):
    # All merges use the mandatory queue. Main repeats host checks only.
    if event == "push":
        return False
    if event not in {"pull_request", "merge_group"}:
        return True
    return not paths or not all(map(documentation, paths))


def profiles(catalog, defaults):
    boards = [b["id"] for b in catalog["boards"]]
    if not boards or len(set(boards)) != len(boards) or set(boards) != set(defaults):
        raise ValueError("Board defaults and catalog disagree")
    if any(not re.fullmatch("[a-z0-9-]+", b) for b in boards):
        raise ValueError("Invalid board ID")
    jobs = []
    for board in catalog["boards"]:
        channels = board["contract"]["profiles"]
        modes = ["development"]
        if "community" in channels:
            modes.append("open-ota")
        if "production" in channels and board["releaseEnabled"]:
            modes.append("production")
        if "lab" in channels:
            modes.extend(["rx-only", "lab"])
        jobs.extend({"board": board["id"], "profile": mode} for mode in modes)
    return jobs


def main(event, base):
    package = tomllib.loads(Path("firmware/Cargo.toml").read_text())["package"]
    entries = tomllib.loads(Path("firmware/Cargo.lock").read_text())["package"]
    locked, = [e["version"] for e in entries if e["name"] == package["name"]]
    manifest = json.loads(Path(".release-please-manifest.json").read_text())["firmware"]
    paths = []
    previous = package["version"]
    if event in {"pull_request", "merge_group", "push"}:
        if not re.fullmatch("[0-9a-f]{40}", base) or not int(base, 16):
            raise ValueError("Missing or malformed comparison commit")
        old = subprocess.check_output(["git", "show", base + ":firmware/Cargo.toml"])
        previous = tomllib.loads(old.decode())["package"]["version"]
        diff = subprocess.check_output(["git", "diff", "--no-renames", "--name-only", "-z", base, "HEAD", "--"])
        paths = diff.decode(errors="surrogateescape").split("\0")[:-1]
    validate_versions(package["version"], locked, manifest, previous)
    matrix = profiles(json.loads(Path("firmware/images.json").read_text()),
                      [p.stem for p in Path("firmware/boards").glob("*.defaults")])
    print("matrix=" + json.dumps({"include": matrix}, separators=(",", ":")))
    print("build=" + str(native_required(event, paths)).lower())


if __name__ == "__main__":
    main(*sys.argv[1:])
