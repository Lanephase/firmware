"""Run the BLE ingress callback with a bounded fake consumer."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RUNNER = r"""
#include <assert.h>
#include "ble_ingress.h"

static int gaps, accepted;
static bool full;
void cits_rs_ble_gap(void) { ++gaps; }
bool cits_rs_input(const uint8_t *bytes, size_t len, bool usb, uint32_t epoch) {
    assert(!usb && epoch == 42);
    if (full) return false;
    assert(len == 2 && bytes[0] == 7 && bytes[1] == 0);
    ++accepted;
    return true;
}

int main(void) {
    bool discard = false;
    const uint8_t whole[] = {7, 0}, partial[] = {7, 0, 9}, tail[] = {3, 0, 7, 0};
    full = true;
    assert(!cits_ble_ingest(&discard, whole, 2, 42));
    assert(!discard && gaps == 1);
    full = false;
    assert(cits_ble_ingest(&discard, whole, 2, 42));
    full = true;
    assert(!cits_ble_ingest(&discard, partial, 3, 42));
    assert(discard && gaps == 2);
    full = false;
    assert(!cits_ble_ingest(&discard, tail, 1, 42));
    assert(cits_ble_ingest(&discard, tail, 4, 42));
    assert(!discard && accepted == 2);
    return 0;
}
"""


class BleIngress(unittest.TestCase):
    def test_complete_and_partial_chunk_loss(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "ingress"
            subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main"),
                 "-x", "c", "-", "-o", str(binary)],
                input=RUNNER, text=True, check=True,
            )
            subprocess.run([str(binary)], check=True)
