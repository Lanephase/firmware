"""Drive main/license.c on the host and sign with scripts/license.py, end to end."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
    import ctg1
    import license as tool

OPS = ctg1.SCHEMA["licenseOps"]
STATUS = ctg1.SCHEMA["credentialStatus"]
FLAG = ctg1.SCHEMA["licenseFlags"]
OWNER, BONDED, NOBODY = 1, 2, 0
ISSUED = 1_766_275_200
LICENCE = '{"v":1,"id":"LP-26-0001","iat":%d,"f":["live"]}' % ISSUED


def crypto_flags():
    """Compiler flags for libcrypto, or None when OpenSSL 3 headers are missing."""
    for command in (["pkg-config", "--cflags", "--libs", "libcrypto"],):
        if shutil.which(command[0]):
            result = subprocess.run(command, capture_output=True, text=True)
            if result.returncode == 0:
                return result.stdout.split()
    for prefix in ("/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3"):
        if (Path(prefix) / "include/openssl/ec.h").exists():
            return [f"-I{prefix}/include", f"-L{prefix}/lib", "-lcrypto"]
    if Path("/usr/include/openssl/ec.h").exists():
        return ["-lcrypto"]
    return None


def p256_key(directory, name):
    path = Path(directory) / name
    subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256",
                    "-out", str(path)], check=True, capture_output=True)
    return path


class Receiver:
    def __init__(self, binary):
        self.process = subprocess.Popen([str(binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def __call__(self, op, payload=b"", usb=True, epoch=OWNER):
        self.process.stdin.write(f"{int(usb)} {epoch} {op} {payload.hex() or '-'}\n")
        self.process.stdin.flush()
        status, body = self.process.stdout.readline().split()
        return int(status), bytes.fromhex(body)

    def command(self, text):
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def close(self):
        self.process.stdin.close()
        self.process.wait(5)
        self.process.stdout.close()


@unittest.skipIf(crypto_flags() is None, "OpenSSL 3 development headers are required")
class SignedLicence(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.work.name) / "license_host"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations",
                        "-I", str(ROOT / "main"), str(ROOT / "tests/c/license_host.c"), "-o", str(cls.binary),
                        *crypto_flags()], check=True)
        cls.issuer_key = p256_key(cls.work.name, "issuer.pem")
        cls.other_key = p256_key(cls.work.name, "other.pem")
        cls.issuer = tool.point_from_pem(cls.issuer_key.read_bytes())
        cls.other = tool.point_from_pem(cls.other_key.read_bytes())

    @classmethod
    def tearDownClass(cls):
        cls.work.cleanup()

    def setUp(self):
        self.rx = Receiver(self.binary)
        self.addCleanup(self.rx.close)

    def provision(self):
        status, body = self.rx(OPS["provision"], self.issuer)
        self.assertEqual(status, STATUS["ok"])
        self.assertTrue(body[0] & FLAG["provisioned"])

    def device(self):
        status, body = self.rx(OPS["read"])
        self.assertEqual(status, STATUS["ok"])
        return tool.describe(body)[1]

    def test_unprovisioned_receiver_is_inert(self):
        status, body = self.rx(OPS["status"])
        self.assertEqual((status, body[0] & FLAG["provisioned"]), (STATUS["ok"], 0))
        for op in ("read", "prove", "remove"):
            payload = bytes(32) if op == "prove" else b""
            self.assertEqual(self.rx(OPS[op], payload)[0], STATUS["unsupported"])
        record = bytes(64) + b'{"a":1}'
        self.assertEqual(self.rx(OPS["install"], record)[0], STATUS["unsupported"])

    def test_issuer_key_is_write_once_over_usb_and_must_be_on_the_curve(self):
        self.assertEqual(self.rx(OPS["provision"], self.issuer, usb=False)[0], STATUS["session"])
        bad = bytearray(self.issuer)
        bad[-1] ^= 1
        self.assertEqual(self.rx(OPS["provision"], bytes(bad))[0], STATUS["invalid"])
        self.assertEqual(self.rx(OPS["provision"], b"\x02" + self.issuer[1:])[0], STATUS["invalid"])
        self.provision()
        self.assertEqual(self.rx(OPS["provision"], self.other)[0], STATUS["exists"])

    def test_issued_licence_installs_reads_back_and_survives_status(self):
        self.provision()
        device = self.device()
        self.assertEqual(device, self.device(), "the device key is created once")
        text = '{ "v": 1, "id": "LP-26-0007", "iat": %d, "f": ["live", "lab"], "to": "Grüße" }' % ISSUED
        record = tool.issue(text, device, self.issuer, self.issuer_key)
        self.assertEqual(record[64:], ('{"v":1,"id":"LP-26-0007","iat":%d,"f":["live","lab"],"to":"Grüße"}' % ISSUED).encode())
        status, body = self.rx(OPS["install"], record, usb=False, epoch=BONDED)
        self.assertEqual(status, STATUS["ok"])
        flags, point, signature, data = tool.describe(body)
        self.assertIn("licensed", flags)
        self.assertEqual((point, signature + data), (device, record))
        self.assertTrue(tool.check_record(signature + data, point, self.issuer))
        status, body = self.rx(OPS["status"], usb=False, epoch=BONDED)
        self.assertEqual(body[0] & FLAG["licensed"], FLAG["licensed"])
        self.assertEqual(int.from_bytes(body[2:4], "little"), len(record) - 64)
        self.assertEqual(body[4:], bytes(len(body) - 4), "status discloses no key or record")

    def test_foreign_device_wrong_issuer_and_tampering_are_rejected(self):
        self.provision()
        device = self.device()
        foreign = tool.point_from_pem(p256_key(self.work.name, "foreign.pem").read_bytes())
        cases = {
            "other device": tool.sign(tool.transcript(b"L", foreign, b'{"v":1}'), self.issuer_key) + b'{"v":1}',
            "other issuer": tool.sign(tool.transcript(b"L", device, b'{"v":1}'), self.other_key) + b'{"v":1}',
            "proof label": tool.sign(tool.transcript(b"P", device, b'{"v":1}'), self.issuer_key) + b'{"v":1}',
        }
        record = tool.issue(LICENCE, device, self.issuer, self.issuer_key)
        flipped = bytearray(record)
        flipped[-2] ^= 1
        cases["tampered"] = bytes(flipped)
        spaced = b'{"v": 1}'
        cases["not minified"] = tool.sign(tool.transcript(b"L", device, spaced), self.issuer_key) + spaced
        for name, candidate in cases.items():
            with self.subTest(name):
                self.assertEqual(self.rx(OPS["install"], candidate)[0], STATUS["invalid"])
        self.assertFalse(self.rx(OPS["status"])[1][0] & FLAG["licensed"])

    def test_corrupted_storage_stops_counting_as_licensed(self):
        self.provision()
        device = self.device()
        self.assertEqual(self.rx(OPS["install"], tool.issue(LICENCE, device, self.issuer, self.issuer_key))[0], 0)
        self.rx.command("corrupt")
        status, body = self.rx(OPS["read"])
        self.assertEqual(status, STATUS["ok"])
        self.assertEqual(body[0] & FLAG["licensed"], 0)
        self.assertEqual(tool.describe(body)[3], b"")

    def test_proof_binds_a_fresh_challenge_to_the_device_key(self):
        self.provision()
        device = self.device()
        nonce = bytes(range(32))
        status, body = self.rx(OPS["prove"], nonce, usb=False, epoch=BONDED)
        self.assertEqual(status, STATUS["ok"])
        _, point, proof, _ = tool.describe(body)
        self.assertEqual(point, device)
        self.assertTrue(tool.check_proof(device, nonce, proof))
        self.assertFalse(tool.check_proof(device, bytes(32), proof))
        self.assertFalse(tool.verify(self.issuer, tool.transcript(b"P", device, nonce), proof))

    def test_sessions_and_owner_rules(self):
        self.provision()
        device = self.device()
        record = tool.issue(LICENCE, device, self.issuer, self.issuer_key)
        for op, payload in (("status", b""), ("read", b""), ("install", record), ("prove", bytes(32))):
            self.assertEqual(self.rx(OPS[op], payload, usb=False, epoch=NOBODY)[0], STATUS["session"])
        self.assertEqual(self.rx(OPS["install"], record, usb=False, epoch=BONDED)[0], STATUS["ok"])
        self.assertEqual(self.rx(OPS["remove"], usb=False, epoch=BONDED)[0], STATUS["session"])
        status, body = self.rx(OPS["remove"], usb=False, epoch=OWNER)
        self.assertEqual((status, body[0] & FLAG["licensed"]), (STATUS["ok"], 0))
        self.assertEqual(self.rx(OPS["remove"])[0], STATUS["missing"])

    def test_lengths_storage_failures_and_failed_replies_are_zeroed(self):
        self.assertEqual(self.rx(OPS["provision"], self.issuer[:64])[0], STATUS["invalid"])
        self.assertEqual(self.rx(9)[0], STATUS["invalid"])
        self.rx.command("fail")
        status, body = self.rx(OPS["status"])
        self.assertEqual((status, body), (STATUS["storage"], bytes(len(body))))

    def issue(self, ledger, **options):
        options.setdefault("features", ["live", "rec"])
        with tool.Ledger(ledger) as book:
            return tool.issue_to(self.rx, self.issuer, book, key_file=self.issuer_key, log=lambda *_: None, **options)

    def events(self, ledger):
        return [tool.json.loads(line) for line in Path(ledger).read_text().splitlines()]

    def test_issue_provisions_only_when_asked_then_signs_records_installs_and_proves(self):
        ledger = Path(self.work.name) / "one" / "ledger.jsonl"
        with self.assertRaisesRegex(tool.IssueError, "--provision"):
            self.issue(ledger)
        self.assertEqual(self.events(ledger), [], "nothing is signed for an unprovisioned receiver")
        value = self.issue(ledger, provision=True, to="Example University", expires=tool.last_day("2030-12-31"))
        year = tool.datetime.datetime.now(tool.datetime.timezone.utc).year % 100
        self.assertEqual(value["id"], "LP-%02d-0001" % year)
        self.assertEqual((value["f"], value["to"], value["exp"]), (["live", "rec"], "Example University", 1924991999))
        signed, installed = self.events(ledger)
        device = self.device()
        self.assertEqual((signed["event"], signed["id"], signed["device"]), ("signed", value["id"], device.hex()))
        self.assertEqual(signed["licence"], value)
        self.assertEqual((installed["event"], installed["id"], installed["replaced"]), ("installed", value["id"], None))
        status, body = self.rx(OPS["read"])
        _, point, signature, data = tool.describe(body)
        self.assertEqual((signature + data).hex(), signed["record"])
        self.assertTrue(tool.check_record(signature + data, point, self.issuer))
        self.assertEqual(ledger.stat().st_mode & 0o777, 0o600)
        self.assertEqual(ledger.parent.stat().st_mode & 0o777, 0o700)

    def test_issue_refuses_to_overwrite_unless_told_and_numbers_continue(self):
        ledger = Path(self.work.name) / "two.jsonl"
        first = self.issue(ledger, provision=True)
        with self.assertRaisesRegex(tool.IssueError, "already holds licence %s" % first["id"]):
            self.issue(ledger)
        second = self.issue(ledger, replace=True, features=["live", "rec", "lab"])
        self.assertEqual(int(second["id"][-4:]), int(first["id"][-4:]) + 1)
        self.assertEqual(self.events(ledger)[-1]["replaced"], first["id"])
        self.assertEqual([e["event"] for e in self.events(ledger)], ["signed", "installed"] * 2)

    def test_issue_rejects_a_recorded_number_before_signing(self):
        ledger = Path(self.work.name) / "three.jsonl"
        self.issue(ledger, provision=True, ident="LP-X-1")
        with self.assertRaisesRegex(tool.IssueError, "LP-X-1 is already in"):
            self.issue(ledger, replace=True, ident="LP-X-1")
        self.assertEqual(len(self.events(ledger)), 2)

    def test_failed_install_keeps_the_signed_record_in_the_ledger(self):
        ledger = Path(self.work.name) / "four.jsonl"
        rx = self.rx

        def failing(op, payload):
            if op == OPS["install"]:
                rx.command("fail")
            return rx(op, payload)

        self.rx = failing
        with self.assertRaisesRegex(tool.IssueError, "install: receiver answered storage.*signed and recorded"):
            self.issue(ledger, provision=True)
        self.rx = rx
        rx.command("fail")
        self.assertEqual([e["event"] for e in self.events(ledger)], ["signed"])
        self.assertNotIn("licensed", tool.describe(self.rx(OPS["status"])[1])[0])

    def test_ledger_numbers_per_year_and_refuses_damaged_lines(self):
        ledger = Path(self.work.name) / "five.jsonl"
        ledger.write_text('{"event":"signed","id":"LP-26-0009"}\n{"event":"signed","id":"LP-26-12"}\n'
                          '{"event":"signed","id":"custom"}\n\n')
        with tool.Ledger(ledger) as book:
            self.assertEqual(book.next_id(1_767_225_600), "LP-26-0010")  # 2026-01-01
            self.assertEqual(book.next_id(1_798_761_600), "LP-27-0001")  # 2027-01-01
        with open(ledger, "a") as f:
            f.write("not json\n")
        with self.assertRaisesRegex(tool.IssueError, "line 5 is not a ledger event"):
            with tool.Ledger(ledger):
                pass

class LicenceTool(unittest.TestCase):
    def test_minify_and_signature_encoding(self):
        self.assertEqual(tool.minify('{\n  "a": [1, 2],\n  "b": "x y"\n}'), b'{"a":[1,2],"b":"x y"}')
        self.assertEqual(tool.minify('{"a":"x\\u007f"}'), b'{"a":"x\\u007f"}')
        for text in ("[]", "{}", "1", '{"a":"' + "x" * 400 + '"}'):
            with self.subTest(text[:10]), self.assertRaises(ValueError):
                tool.minify(text)
        raw = bytes([0x80] + [1] * 31 + [0] * 31 + [5])
        self.assertEqual(tool.der_to_raw(tool.raw_to_der(raw)), raw)
        with self.assertRaises(ValueError):
            tool.der_to_raw(tool.raw_to_der(bytes(64)))

    def test_licence_schema(self):
        good = {"v": 1, "id": "LP-26-0007", "iat": ISSUED, "f": ["live", "rec", "lab"]}
        self.assertEqual(tool.licence_errors(good), [])
        self.assertEqual(tool.licence_errors({**good, "exp": ISSUED + 1, "to": "HsH Fak. IV"}), [])
        self.assertEqual(tool.FEATURES, ("live", "rec", "lab"))
        broken = {
            "unknown field": {**good, "tier": "pro"},
            "version": {**good, "v": 2}, "boolean version": {**good, "v": True},
            "missing id": {k: v for k, v in good.items() if k != "id"},
            "id characters": {**good, "id": "LP 26"}, "id length": {**good, "id": "x" * 33},
            "iat text": {**good, "iat": "2026-12-21"}, "iat milliseconds": {**good, "iat": ISSUED * 1000},
            "exp before iat": {**good, "exp": ISSUED}, "exp null": {**good, "exp": None},
            "no features": {**good, "f": []}, "unknown feature": {**good, "f": ["live", "pro"]},
            "duplicate feature": {**good, "f": ["live", "live"]}, "features text": {**good, "f": "live"},
            "empty to": {**good, "to": ""}, "control in to": {**good, "to": "a\nb"},
            "padded to": {**good, "to": " HsH"}, "long to": {**good, "to": "x" * 65},
        }
        for name, value in broken.items():
            with self.subTest(name):
                self.assertNotEqual(tool.licence_errors(value), [])
        self.assertNotEqual(tool.licence_errors([good]), [])

    def test_builder_and_signing_refuse_invalid_licences(self):
        value = tool.build("LP-26-0007", ["live"], to="HsH", expires=ISSUED + 86400, issued=ISSUED)
        self.assertEqual(value, {"v": 1, "id": "LP-26-0007", "iat": ISSUED, "f": ["live"],
                                 "exp": ISSUED + 86400, "to": "HsH"})
        self.assertNotIn("exp", tool.build("LP-1", ["live"]))
        with tempfile.TemporaryDirectory() as directory:
            key = p256_key(directory, "issuer.pem")
            issuer = tool.point_from_pem(subprocess.run(["openssl", "pkey", "-in", str(key), "-pubout"],
                                                        check=True, capture_output=True).stdout)
            device = tool.point_from_pem(subprocess.run(["openssl", "pkey", "-in", str(p256_key(directory, "d.pem")),
                                                         "-pubout"], check=True, capture_output=True).stdout)
            with self.assertRaisesRegex(ValueError, "unknown feature|f must"):
                tool.issue('{"v":1,"id":"LP-1","iat":%d,"f":["pro"]}' % ISSUED, device, issuer, key)
            record = tool.issue('{"anything":1}', device, issuer, key, schema=False)
            self.assertTrue(tool.check_record(record, device, issuer))

    def test_request_layout_and_reply_matching(self):
        frame = tool.request(7, OPS["install"], b"x")
        self.assertEqual(frame[:16], b"CTG1\x01\x11\x10\x00\x07\x00\x00\x00\x02\x01\x00\x00")
        reply = ctg1.prefix("licensed") + bytes([7, 0, 0, 0, 2, 1, 0, 0]) + bytes(tool.REPLY)
        self.assertEqual(tool.parse_reply(reply, 7, 2), (0, bytes(tool.REPLY)))
        self.assertIsNone(tool.parse_reply(reply, 8, 2))
        self.assertIsNone(tool.parse_reply(reply[:-1], 7, 2))


if __name__ == "__main__":
    unittest.main()
