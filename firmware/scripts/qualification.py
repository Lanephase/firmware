"""Validate release coverage before any GitHub call. Keep evidence outside the public package."""
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "protocol/ctg1/schema.json"
PLATFORMS = ("iPhone", "iPad", "macOS", "visionOS")
BASE = {"pairing", "reconnect", "capture", "persistence", "interruptedTransfer",
        "compatibility", "legacyReceiver", "incompatibleReceiver", "previousApp"}
MODES = {"lab-ota": {"signedUpdate", "rollback", "wrongImage", "wrongKey", "unsignedRejected", "crossProfileRejected"},
         "lab-recovery": {"usbRecovery", "signedInitialApp", "secureBootOff", "labCapability"},"ota": {"signedUpdate", "rollback", "wrongImage"},
         "open-ota": {"signedUpdate", "rollback", "wrongImage", "wrongKey", "unsignedRejected"},
         "open-recovery": {"usbRecovery", "signedInitialApp", "secureBootOff"},
         "recovery": {"usbRecovery", "credentialLifecycle"}}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def validate(report, index_bytes, schema_bytes):
    index = json.loads(index_bytes)
    if (report.get("schema") != 1 or report.get("tag") != index["tag"]
            or report.get("contractSHA256") != digest(schema_bytes)
            or report.get("indexSHA256") != digest(index_bytes)):
        raise ValueError("Qualification does not match the signed release and contract")
    required = {(i["board"], i["mode"], i["sha256"], p)
                for i in index["images"] for p in PLATFORMS}
    builds = {}
    for row in report["runs"]:
        key = (row["board"], row["mode"], row["imageSHA256"], row["platform"])
        if key not in required or row.get("physical") is not True:
            raise ValueError(f"Unexpected, duplicate or simulated run: {key}")
        required.remove(key)
        for field in ("osVersion", "boardRevision", "appBuild", "previousAppBuild", "legacyVersion"):
            value = row[field]
            if (not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9._+()-]*[0-9][A-Za-z0-9._+()-]*", value)
                    or value.lower() in {"0", "0.0.0"}):
                raise ValueError(f"Missing qualification identity: {field}")
        pair = (row["appBuild"], row["previousAppBuild"])
        if pair[0] == pair[1] or builds.setdefault(row["platform"], pair) != pair:
            raise ValueError("Inconsistent app builds")
        if not re.fullmatch("[0-9a-f]{64}", row["logSHA256"]) or len(set(row["logSHA256"])) == 1:
            raise ValueError("Missing test log digest")
        checks = BASE | MODES[row["mode"]]
        if row["platform"] != "macOS":
            checks = checks - {"usbRecovery"}
        if row["platform"] in ("iPhone", "iPad"):
            checks |= {"backgroundReconnect"}
        results = row["results"]
        if not checks.issubset(results) or any(v != "pass" for v in results.values()):
            raise ValueError(f"Missing or unsuccessful checks: {key}")
    if required:
        raise ValueError(f"Missing hardware runs: {sorted(required)}")


def require_evidence(path, index):
    report = json.loads(path.read_bytes())
    validate(report, index.read_bytes(), SCHEMA.read_bytes())
    for row in report["runs"]:
        expected = row["logSHA256"]
        log = path.parent / (expected + ".log")
        if not log.stat().st_size or digest(log.read_bytes()) != expected:
            raise ValueError("Missing or modified hardware log")
