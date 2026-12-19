import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1] / "scripts"), *sys.path]):
    import qualification as q


CLIENTS = json.dumps({"platforms": {
    "Desktop": {"add": ["backgroundReconnect"]},
    "Handheld": {"add": ["backgroundReconnect"], "omit": ["usbRecovery"]},
}}).encode()


class Qualification(unittest.TestCase):
    def setUp(self):
        self.index = json.dumps(dict(tag="v1.0.0", images=[
            dict(board="test", mode=mode, sha256=q.digest(mode.encode())) for mode in q.MODES
        ])).encode()
        self.report = dict(schema=1, tag="v1.0.0", indexSHA256=q.digest(self.index),
                           contractSHA256=q.digest(b"schema"), clientsSHA256=q.digest(CLIENTS), runs=[
            dict(board="test", mode=mode, imageSHA256=q.digest(mode.encode()), platform=p,
                 physical=True, osVersion="27.0", appBuild="0.2.0+2", previousAppBuild="0.1.0+1",
                 legacyVersion="0.9.0", boardRevision="A1", logSHA256=q.digest(b"test"),
                 results=dict.fromkeys(q.BASE | q.MODES[mode] | {"backgroundReconnect"}, "pass"))
            for mode in q.MODES for p in json.loads(CLIENTS)["platforms"]])

    def test_exact_matrix(self):
        q.validate(self.report, self.index, b"schema", CLIENTS)
        for index, schema in [(self.index+b" ", b"schema"), (self.index, b"changed")]:
            with self.assertRaises(ValueError):
                q.validate(self.report, index, schema, CLIENTS)
        rows = self.report["runs"]
        for change in (dict(physical=False), dict(imageSHA256="bad"), dict(appBuild="pending"),
                       dict(results={}), dict(results={**rows[0]["results"], "rollback": "fail"})):
            with self.assertRaises(ValueError):
                q.validate(dict(self.report, runs=[dict(rows[0], **change), *rows[1:]]), self.index, b"schema", CLIENTS)
        for runs in [rows[:-1], [*rows, rows[0]]]:
            with self.assertRaises(ValueError):
                q.validate(dict(self.report, runs=runs), self.index, b"schema", CLIENTS)

    def test_client_matrix(self):
        for clients in ({}, {"platforms": {}}, {"platforms": {"A": {"omit": ["usbRecovery"]}}},
                        {"platforms": {"A": {"omit": ["nope"]}}}, {"platforms": {"A": {"extra": []}}}):
            with self.assertRaises(ValueError):
                q.client_platforms(json.dumps(clients).encode())
        other = json.dumps({"platforms": {"Desktop": {}}}).encode()
        with self.assertRaises(ValueError):
            q.validate(self.report, self.index, b"schema", other)

    def test_modified_log(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            (path/"report").write_text(json.dumps(self.report))
            (path/"index").write_bytes(self.index)
            (path/"schema").write_bytes(b"schema")
            (path/"clients").write_bytes(CLIENTS)
            log = path/(q.digest(b"test")+".log")
            with patch.object(q, "SCHEMA", path/"schema"):
                log.write_bytes(b"test")
                q.require_evidence(path/"report", path/"index", path/"clients")
                log.write_bytes(b"changed")
                with self.assertRaises(ValueError):
                    q.require_evidence(path/"report", path/"index", path/"clients")
