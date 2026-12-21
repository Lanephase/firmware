#!/usr/bin/env python3
"""Signed Lanephase licences: sign on a trusted host, provision and install over USB.

A licence is the issuer's ECDSA P-256/SHA-256 signature over

    "Lanephase-License-v1" || "L" || SHA-256(device point) || minified JSON

followed by the JSON bytes. The receiver stores it and returns it unchanged. A
client trusts it only after verifying it with its own copy of the issuer key and
checking a fresh device proof, "P" || SHA-256(device point) || 32 random bytes.

The issuer's private key stays in fnox as LANEPHASE_LICENSE_P256_PEM. OpenSSL 3
reads it through a pipe. --key-file exists for tests and throwaway keys.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import tempfile
import time

import ctg1

ROOT = Path(__file__).resolve().parents[1]
PUBLIC = ROOT / "license-public.pem"
FNOX_KEY = "LANEPHASE_LICENSE_P256_PEM"
SPEC = ctg1.SCHEMA["license"]
DOMAIN = SPEC["domain"].encode()
JSON_MAX = SPEC["jsonMax"]
VERSION = SPEC["version"]
FEATURES = tuple(SPEC["features"])
REPLY = SPEC["reply"]
OPS = ctg1.SCHEMA["licenseOps"]
FLAGS = ctg1.SCHEMA["licenseFlags"]
STATUS = {value: name for name, value in ctg1.SCHEMA["credentialStatus"].items()}
HEADER = struct.Struct("<4sBBHIBBBB")
assert HEADER.size == ctg1.HEADERS["license"] == ctg1.HEADERS["licensed"]
# DER SubjectPublicKeyInfo prefix of an uncompressed P-256 point.
SPKI = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200")
ORDER = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
# Body offsets: flags, reserved, JSON length, device point, signature, JSON.
POINT, SIGNATURE, JSON_AT = 4, 69, 133


def minify(text):
    """Return the canonical stored form of a licence object, or raise ValueError."""
    value = json.loads(text)
    if not isinstance(value, dict) or not value:
        raise ValueError("A licence is a non-empty JSON object")
    # json.dumps escapes C0 controls but not DEL, which the receiver rejects.
    data = json.dumps(value, separators=(",", ":"), ensure_ascii=False).replace("\x7f", "\\u007f").encode()
    if len(data) > JSON_MAX:
        raise ValueError(f"Licence JSON exceeds {JSON_MAX} bytes")
    return data


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _text(value, limit):
    return (isinstance(value, str) and 0 < len(value) <= limit and value == value.strip()
            and not any(ord(c) < 0x20 or 0x7F <= ord(c) < 0xA0 for c in value))


def licence_errors(value):
    """Return the ways an object breaks licence schema 1 (docs/LICENSING.md); empty if none."""
    if not isinstance(value, dict):
        return ["a licence is a JSON object"]
    errors = [f"unknown field {key!r}" for key in value if key not in ("v", "id", "iat", "exp", "f", "to")]
    if value.get("v") != VERSION or not _integer(value.get("v")):
        errors.append(f"v must be {VERSION}")
    ident = value.get("id")
    if not _text(ident, 32) or not all(c.isascii() and (c.isalnum() or c in "._-") for c in ident):
        errors.append("id must be 1-32 characters from A-Z a-z 0-9 . _ -")
    issued = value.get("iat")
    if not _integer(issued) or not 1_700_000_000 <= issued < 2**32:
        errors.append("iat must be a Unix time in seconds")
    if "exp" in value:
        expires = value["exp"]
        if not _integer(expires) or expires >= 2**32 or (_integer(issued) and expires <= issued):
            errors.append("exp must be a Unix time in seconds after iat")
    features = value.get("f")
    if (not isinstance(features, list) or not features
            or any(not isinstance(name, str) or name not in FEATURES for name in features)
            or len(set(features)) != len(features)):
        errors.append("f must list distinct features from " + ", ".join(FEATURES))
    if "to" in value and not _text(value["to"], 64):
        errors.append("to must be 1-64 printable characters")
    return errors


def build(ident, features, to=None, expires=None, issued=None):
    """Return a schema 1 licence object issued now unless told otherwise."""
    value = {"v": VERSION, "id": ident, "iat": int(time.time()) if issued is None else issued, "f": features}
    if expires is not None:
        value["exp"] = expires
    if to is not None:
        value["to"] = to
    return value


def point_from_pem(pem):
    """Return the 65-byte point of a P-256 public or private PEM key."""
    command = ["openssl", "pkey", "-pubout", "-outform", "DER"]
    if b"PUBLIC KEY" in pem:
        command.insert(2, "-pubin")
    der = subprocess.run(command, input=pem, capture_output=True, check=True).stdout
    if len(der) != len(SPKI) + 65 or not der.startswith(SPKI) or der[len(SPKI)] != 4:
        raise ValueError("Not a P-256 key")
    return der[len(SPKI):]


def pem_from_point(point):
    if len(point) != 65 or point[0] != 4:
        raise ValueError("Expected an uncompressed P-256 point")
    return subprocess.run(["openssl", "pkey", "-pubin", "-inform", "DER"], input=SPKI + point,
                          capture_output=True, check=True).stdout


def transcript(label, point, tail):
    return DOMAIN + label + hashlib.sha256(point).digest() + tail


def _der_integer(value):
    data = value.to_bytes(33, "big").lstrip(b"\x00")
    if not data or data[0] & 0x80:
        data = b"\x00" + data
    return b"\x02" + bytes([len(data)]) + data


def raw_to_der(raw):
    body = _der_integer(int.from_bytes(raw[:32], "big")) + _der_integer(int.from_bytes(raw[32:], "big"))
    return b"\x30" + bytes([len(body)]) + body


def der_to_raw(der):
    if len(der) < 8 or der[0] != 0x30 or der[1] != len(der) - 2:
        raise ValueError("Malformed ECDSA signature")
    values, at = [], 2
    for _ in range(2):
        if der[at] != 2:
            raise ValueError("Malformed ECDSA signature")
        size = der[at + 1]
        values.append(int.from_bytes(der[at + 2:at + 2 + size], "big"))
        at += 2 + size
    if at != len(der) or not all(0 < v < ORDER for v in values):
        raise ValueError("Malformed ECDSA signature")
    return b"".join(v.to_bytes(32, "big") for v in values)


CHILD = """
import os, subprocess, sys
key = os.environ.pop(sys.argv[1]).encode()
sys.exit(subprocess.run(sys.argv[2:], input=key, env={"PATH": os.environ["PATH"]}).returncode)
"""


def sign(data, key_file=None):
    """Sign data with the issuer key and return a raw 64-byte signature."""
    with tempfile.TemporaryDirectory() as work:
        message = Path(work) / "message"
        message.write_bytes(data)
        command = ["dgst", "-sha256", "-sign"]
        if key_file:
            result = subprocess.run(["openssl", *command, str(key_file), str(message)], capture_output=True)
        else:
            env = {"HOME": str(Path.home()), "PATH": os.environ["PATH"]}
            result = subprocess.run(
                ["fnox", "--no-daemon", "--non-interactive", "exec", "--only", FNOX_KEY, "--",
                 sys.executable, "-I", "-S", "-c", CHILD, FNOX_KEY, "openssl", *command, "/dev/stdin",
                 str(message)], cwd="/", env=env, capture_output=True)
        if result.returncode:
            raise ValueError("Unable to sign. Check fnox, the key and OpenSSL 3.")
        return der_to_raw(result.stdout)


def verify(point, data, signature):
    if len(signature) != 64:
        return False
    try:
        der = raw_to_der(signature)
    except ValueError:
        return False
    with tempfile.TemporaryDirectory() as work:
        key, sig, message = (Path(work) / name for name in ("key.pem", "sig", "message"))
        key.write_bytes(pem_from_point(point))
        sig.write_bytes(der)
        message.write_bytes(data)
        return subprocess.run(["openssl", "dgst", "-sha256", "-verify", str(key), "-signature", str(sig),
                               str(message)], capture_output=True).returncode == 0


def issue(text, device, issuer, key_file=None, schema=True):
    """Return signature || JSON for one device point, checked against the issuer point.

    schema=False signs any object; only the firmware tests use it, since the receiver
    stores the JSON without reading it."""
    data = minify(text)
    if schema and (errors := licence_errors(json.loads(data))):
        raise ValueError("Not a valid licence: " + "; ".join(errors))
    record = sign(transcript(b"L", device, data), key_file) + data
    if not check_record(record, device, issuer):
        raise ValueError("The signing key does not match the issuer public key")
    return record


def check_record(record, device, issuer):
    data = record[64:]
    try:
        if minify(data) != data:
            return False
    except (ValueError, UnicodeDecodeError):
        return False
    return verify(issuer, transcript(b"L", device, data), record[:64])


def check_proof(device, nonce, signature):
    return verify(device, transcript(b"P", device, nonce), signature)


def request(request_id, op, payload=b""):
    frame = HEADER.pack(ctg1.MAGIC, ctg1.VERSION, ctg1.TYPES["license"], HEADER.size, request_id, op, 1, 0, 0)
    return frame + payload


def parse_reply(frame, request_id, op):
    """Return (status, body) of a matching type 18 frame, else None."""
    if len(frame) != HEADER.size + REPLY or not ctg1.is_type(frame, "licensed"):
        return None
    fields = HEADER.unpack_from(frame)
    if fields[4:7] != (request_id, op, 1) or fields[8] != 0:
        return None
    return fields[7], frame[HEADER.size:]


def describe(body):
    names = [name for name, bit in FLAGS.items() if body[0] & bit]
    size = int.from_bytes(body[2:4], "little")
    return names, body[POINT:SIGNATURE], body[SIGNATURE:JSON_AT], body[JSON_AT:JSON_AT + size]


def exchange(port, op, payload=b""):
    request_id = secrets.randbits(32)
    port.write(b"\x00" + ctg1.record(request(request_id, op, payload)))
    deadline = time.monotonic() + 10
    partial = bytearray()
    while time.monotonic() < deadline:
        byte = port.read(1)
        if not byte:
            continue
        if byte != b"\x00":
            if len(partial) <= 2 * (HEADER.size + REPLY):
                partial.extend(byte)
            continue
        frame = ctg1.open_record(bytes(partial))
        partial.clear()
        reply = frame and parse_reply(frame, request_id, op)
        if reply:
            return reply
    raise TimeoutError("No licence reply")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--public", type=Path, default=PUBLIC, help="issuer public key (PEM)")
    commands = parser.add_subparsers(dest="command", required=True)
    s = commands.add_parser("sign", help="issue a licence for one device point")
    s.add_argument("--device", required=True, help="device point from 'usb PORT read' (hex)")
    body = s.add_mutually_exclusive_group(required=True)
    body.add_argument("--json", help="complete licence object, or @file")
    body.add_argument("--id", help="licence number; builds the object from the options below")
    s.add_argument("--features", help="comma-separated, from " + ", ".join(FEATURES))
    s.add_argument("--to", help="licensee shown in the app (organisation, not a person)")
    s.add_argument("--expires", help="last valid day, YYYY-MM-DD (UTC); omit for no expiry")
    s.add_argument("--key-file", type=Path, help="private PEM instead of fnox (tests only)")
    v = commands.add_parser("verify", help="check a licence record")
    v.add_argument("--device", required=True)
    v.add_argument("--record", required=True)
    u = commands.add_parser("usb", help="talk to a receiver over USB")
    u.add_argument("port")
    u.add_argument("op", choices=["status", "read", "provision", "install", "prove", "remove"])
    u.add_argument("--record", help="licence record for install (hex)")
    args = parser.parse_args()

    issuer = point_from_pem(args.public.read_bytes()) if args.public.exists() else None
    if issuer is None and (args.command != "usb" or args.op in ("provision", "read", "install")):
        sys.exit(f"Missing issuer public key {args.public}")
    if args.command == "sign":
        if args.json is not None:
            if args.features or args.to or args.expires:
                sys.exit("--features, --to and --expires build a licence; do not combine them with --json")
            text = Path(args.json[1:]).read_text() if args.json.startswith("@") else args.json
        else:
            if not args.features:
                sys.exit("--id needs --features")
            expires = None
            if args.expires:
                day = datetime.date.fromisoformat(args.expires)
                expires = int(datetime.datetime.combine(day, datetime.time.max, datetime.timezone.utc).timestamp())
            text = json.dumps(build(args.id, args.features.split(","), args.to, expires))
        try:
            print(issue(text, bytes.fromhex(args.device), issuer, args.key_file).hex())
        except ValueError as error:
            sys.exit(str(error))
    elif args.command == "verify":
        ok = check_record(bytes.fromhex(args.record), bytes.fromhex(args.device), issuer)
        if ok:
            errors = licence_errors(json.loads(bytes.fromhex(args.record)[64:]))
            ok = not errors
            print("valid" if ok else "signed, but not a valid licence: " + "; ".join(errors))
        else:
            print("invalid")
        sys.exit(0 if ok else 1)
    else:
        import serial
        payload = b""
        if args.op == "provision":
            payload = issuer
        elif args.op == "install":
            payload = bytes.fromhex(args.record or "")
        elif args.op == "prove":
            payload = secrets.token_bytes(32)
        with serial.Serial(args.port, 460800, timeout=0.1, write_timeout=5) as port:
            status, body = exchange(port, OPS[args.op], payload)
        if status:
            sys.exit(f"Receiver answered {STATUS.get(status, status)}")
        flags, device, signature, data = describe(body)
        print("flags:", " ".join(flags) or "none")
        if args.op == "prove":
            print("proof:", "valid" if check_proof(device, payload, signature) else "INVALID")
        elif args.op in ("read", "install"):
            print("device:", device.hex())
            if data:
                ok = check_record(signature + data, device, issuer)
                print("licence:", data.decode(), "(valid)" if ok else "(INVALID)")


if __name__ == "__main__":
    main()
