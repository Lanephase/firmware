"""CTG1 host framing, read from protocol/ctg1/schema.json.

A record is a frame (fixed header, payload) followed by its little-endian
CRC-32, COBS-encoded and terminated by a zero byte. The host scripts share
these helpers instead of carrying their own COBS, CRC or header constants.
"""
import json
import zlib
from pathlib import Path
import struct

SCHEMA = json.loads((Path(__file__).resolve().parents[2] / "protocol" / "ctg1" / "schema.json").read_text())
MAGIC = SCHEMA["magic"].encode()
VERSION = SCHEMA["frame"]
TYPES = {name: code for name, (code, _) in SCHEMA["types"].items()}
HEADERS = {name: length for name, (_, length) in SCHEMA["types"].items()}
CRC = struct.Struct("<I")
PREFIX = struct.Struct("<4sBBH")


def prefix(name):
    """The first eight header bytes of a frame type: magic, version, type, header length."""
    return PREFIX.pack(MAGIC, VERSION, TYPES[name], HEADERS[name])


def is_type(frame, name):
    return frame[:PREFIX.size] == prefix(name)


def cobs_encode(data):
    output = bytearray(b"\x00")
    index, code = 0, 1
    for byte in data:
        if byte:
            output.append(byte)
            code += 1
        if not byte or code == 0xFF:
            output[index] = code
            index = len(output)
            output.append(0)
            code = 1
    output[index] = code
    return bytes(output)


def cobs_decode(encoded):
    output = bytearray()
    at = 0
    while at < len(encoded):
        code = encoded[at]
        end = at + code
        if code == 0 or end > len(encoded):
            raise ValueError("malformed COBS record")
        output.extend(encoded[at + 1:end])
        at = end
        if code != 0xFF and at < len(encoded):
            output.append(0)
    return bytes(output)


def record(frame):
    """Seal a frame with its CRC-32 and encode it as one delimited record."""
    return cobs_encode(bytes(frame) + CRC.pack(zlib.crc32(frame))) + b"\x00"


def unseal(data):
    """Return the frame of COBS-decoded record bytes after the CRC check, else None."""
    if len(data) < PREFIX.size + CRC.size or zlib.crc32(data[:-CRC.size]) != CRC.unpack_from(data, len(data) - CRC.size)[0]:
        return None
    return bytes(data[:-CRC.size])


def open_record(encoded):
    """Return the frame of one encoded record (without delimiter) after the CRC check, else None."""
    try:
        return unseal(cobs_decode(encoded))
    except ValueError:
        return None

