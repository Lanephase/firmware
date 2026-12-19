"""New models must not require changes in the app or the signing tools."""
from copy import deepcopy
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import board_contract as bc


class Contract(unittest.TestCase):
    def setUp(self):
        self.board = next(b for b in bc.catalog() if b.get("display"))
        self.board["id"] = "fixture-next"
        self.board["settings"]["code"] = 49

    def test_new_board(self):
        controls = self.board["contract"]["controls"]
        controls["brightness"] = [25, 50, 100]
        controls["dim"] = [0, 30, 45]
        with tempfile.TemporaryDirectory() as work, patch.object(bc, "catalog", return_value=bc.validate([self.board])):
            header = Path(work) / "lp_controls.h"
            bc.header("fixture-next", header)
            self.assertIn("LP_CHOICES_DIM {0,30,45}", header.read_text())
            self.assertIn("LP_DEFAULT_BRIGHTNESS 100", header.read_text())
            self.assertEqual(bc.require_profile("fixture-next", "lab"), self.board)
            del self.board["contract"]["profiles"]["lab"]
            with self.assertRaises(ValueError):
                bc.require_profile("fixture-next", "lab")

    def test_bad_contracts(self):
        for key, value in [("brightness", [0, 100]), ("dim", [0, 45]),
                           ("sleep", [0, 256]), ("sleep", [0, 0])]:
            bad = deepcopy(self.board)
            bad["contract"]["controls"][key] = value
            with self.assertRaises(ValueError):
                bc.validate([bad])
        bad = deepcopy(self.board)
        bad["id"] = "duplicate-code"
        with self.assertRaises(ValueError):
            bc.validate([bad, self.board])
        bad["contract"]["profiles"]["production"].append("recovery")
        with self.assertRaises(ValueError):
            bc.validate([bad])
        bad = deepcopy(self.board)
        del bad["contract"]["profiles"]["lab"]
        with self.assertRaises(ValueError):
            bc.validate([bad])
