import csv
import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import cca_probe


def paired():
    return [dict(zip(cca_probe.FIELDS, ["020000000001", 5900, 4000000, seq, 100000,
                0, 1, 200 + ref * 40, 100, "", ref, "fit" if seq < 50 else "check"]))
            for seq in range(100) for ref in [(seq % 5) * 25000]]


class ProbeChecks(unittest.TestCase):
    def test_reference(self):
        profile = cca_probe.fit(paired())
        self.assertIn("LP_CCA_CHANNEL 0", profile)
        self.assertIn("LP_CCA_GAIN (0.025)", profile)
        for key, value in [("device", "020000000002"), ("armed", 1), ("elapsed_us", 95000),
                           ("reference_us", 60000), ("sequence", 0), ("ticks", 1)]:
            with self.subTest(key=key):
                rows = paired()
                rows[75][key] = value
                with self.assertRaises(ValueError):
                    cca_probe.fit(rows)

    def test_usb(self):
        body = struct.pack("<4sBBH6I6sBB", b"CTG1", 1, 65, 40, 3, 100000, 4000000,
                           230, 2700, 0xffffffff, bytes.fromhex("020000000001"), 4, 2)
        raw = body + struct.pack("<I", zlib.crc32(body))
        wire = b"".join(bytes([len(part)+1]) + part for part in raw.split(b"\0")) + b"\0"
        output = io.StringIO()
        cca_probe.capture(io.BytesIO(b"x"*5000 + b"\0" + wire + wire[:-2] + b"Y\0"), output)
        rows = list(csv.DictReader(io.StringIO(output.getvalue())))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["raw1"], "2700")
        self.assertEqual(rows[0]["mhz"], "5900")
        self.assertEqual(rows[0]["admitted_us"], "")

    def test_calibration_rejects_missing_windows_and_held_out_error(self):
        rows = paired()
        with self.assertRaisesRegex(ValueError, "Need ten measurements"):
            cca_probe.fit(rows[:-1])
        rows[75]["raw0"] += 200_000
        with self.assertRaisesRegex(ValueError, "Reference error"):
            cca_probe.fit(rows)

    def test_calibration_rejects_bad_polarity_and_counter_range(self):
        for field, value, reason in [
            ("final", 0, "Mixed devices"),
            ("raw0", 2**27, "Invalid measurement"),
        ]:
            with self.subTest(field=field):
                rows = paired()
                rows[75][field] = value
                with self.assertRaisesRegex(ValueError, reason):
                    cca_probe.fit(rows)

    def test_firmware_rejects_wrong_device_and_invalid_observations(self):
        source = """
#include <assert.h>
#include <stdint.h>
#include "lp_cca_profile.h"
#include "lp_cca_calibration.h"
int main(void) {
    uint8_t device[6] = {2, 0, 0, 0, 0, 1};
    uint32_t counts[2] = {200, 100};
    uint32_t busy = UINT32_MAX;
    assert(lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    assert(busy >= 1 && busy <= 3); /* Residual margin and floating-point rounding. */
    busy = UINT32_MAX;
    assert(!lp_cca_calibrate(device, 102001, 0, 1, counts, &busy));
    assert(!lp_cca_calibrate(device, 100000, 1, 1, counts, &busy));
    counts[0]--;
    assert(!lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    counts[0]++;
    device[5]++;
    assert(!lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    assert(busy == UINT32_MAX);
}
"""
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            (path / "lp_cca_profile.h").write_text(cca_probe.fit(paired()))
            check = path / "check"
            main = Path(__file__).resolve().parents[1] / "main"
            compiler = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(main),
                        "-I", work, "-x", "c", "-", "-o", str(check)]
            channel = "-DCONFIG_LP_RX_FREQUENCY_MHZ=5900"
            ticks = "-DCONFIG_LP_CCA_WINDOW=4000000"
            subprocess.run(compiler + [channel, ticks], input=source, text=True, check=True)
            subprocess.run([check], check=True)
            for options, message in [
                (["-DCONFIG_LP_RX_FREQUENCY_MHZ=5890", ticks], "Wrong calibration channel"),
                ([channel, "-DCONFIG_LP_CCA_WINDOW=1"], "Wrong calibration window"),
            ]:
                rejected = subprocess.run(
                    compiler + options, input=source, text=True, capture_output=True)
                self.assertNotEqual(rejected.returncode, 0)
                self.assertIn(message, rejected.stderr)
