"""Validate release coverage before any GitHub call. Keep evidence outside the public package.

The firmware defines the checks for each image mode. The client project defines
its platforms in a client matrix, as JSON:
{"platforms": {"<name>": {"add": ["<check>", ...], "omit": ["<check>", ...]}}}
Every image needs one physical run per platform, and every firmware check must
run on at least one platform.
"""
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "protocol/ctg1/schema.json"
BASE = {"pairing", "reconnect", "capture", "persistence", "interruptedTransfer",
        "compatibility", "legacyReceiver", "incompatibleReceiver", "previousApp"}
MODES = {"lab-ota": {"signedUpdate", "rollback", "wrongImage", "wrongKey", "unsignedRejected", "crossProfileRejected"},
         "lab-recovery": {"usbRecovery", "signedInitialApp", "secureBootOff", "labCapability"},"ota": {"signedUpdate", "rollback", "wrongImage"},
         "open-ota": {"signedUpdate", "rollback", "wrongImage", "wrongKey", "unsignedRejected"},
         "open-recovery": {"usbRecovery", "signedInitialApp", "secureBootOff"},
         "recovery": {"usbRecovery", "credentialLifecycle"}}


def digest(data):
    return hashlib.sha256(data).hexdigest()


NAME = re.compile(r"[A-Za-z][A-Za-z0-9 ._-]{0,39}")


def client_platforms(clients_bytes):
    platforms = json.loads(clients_bytes).get("platforms")
    if not isinstance(platforms, dict) or not platforms:
        raise ValueError("The client matrix names no platforms")
    known = BASE.union(*MODES.values())
    result = {}
    for name, rule in platforms.items():
        add, omit = set(rule.get("add", [])), set(rule.get("omit", []))
        if (not NAME.fullmatch(name) or set(rule) - {"add", "omit"} or not omit <= known
                or not all(isinstance(check, str) and NAME.fullmatch(check) for check in add)):
            raise ValueError(f"Invalid client platform {name!r}")
        result[name] = (add, omit)
    for mode, checks in MODES.items():
        uncovered = (BASE | checks) - set.union(*((BASE | checks | add) - omit for add, omit in result.values()))
        if uncovered:
            raise ValueError(f"No client platform runs {sorted(uncovered)} for {mode}")
    return result


def validate(report, index_bytes, schema_bytes, clients_bytes):
    index = json.loads(index_bytes)
    platforms = client_platforms(clients_bytes)
    if (report.get("schema") != 1 or report.get("tag") != index["tag"]
            or report.get("contractSHA256") != digest(schema_bytes)
            or report.get("indexSHA256") != digest(index_bytes)
            or report.get("clientsSHA256") != digest(clients_bytes)):
        raise ValueError("Qualification does not match the signed release, contract and client matrix")
    required = {(i["board"], i["mode"], i["sha256"], p)
                for i in index["images"] for p in platforms}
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
        add, omit = platforms[row["platform"]]
        checks = ((BASE | MODES[row["mode"]]) - omit) | add
        results = row["results"]
        if not checks.issubset(results) or any(v != "pass" for v in results.values()):
            raise ValueError(f"Missing or unsuccessful checks: {key}")
    if required:
        raise ValueError(f"Missing hardware runs: {sorted(required)}")


def require_evidence(path, index, clients):
    report = json.loads(path.read_bytes())
    validate(report, index.read_bytes(), SCHEMA.read_bytes(), clients.read_bytes())
    for row in report["runs"]:
        expected = row["logSHA256"]
        log = path.parent / (expected + ".log")
        if not log.stat().st_size or digest(log.read_bytes()) != expected:
            raise ValueError("Missing or modified hardware log")
