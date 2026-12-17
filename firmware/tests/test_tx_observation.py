"""Exercise the IDF-independent report state machine with a synthetic clock."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RUNNER = r"""
#include <assert.h>
#include "lp_tx_handoff.h"
#include "lp_tx_observation.h"

static unsigned gates, submitted;
static uint32_t gate(uint32_t length, int64_t now) {
    assert(length == 100);
    ++gates;
    return now < 150 ? 0x0dcc0001 : 0;
}

static int32_t driver(void *packet) {
    ++submitted;
    return *(const int32_t *)packet;
}

static void check_handoff(void) {
    int32_t result = -1;
    assert(lp_tx_handoff(130, 130, 100, 0x107, gate, driver, &result) == 0x107);
    assert(gates == 0 && submitted == 0);
    assert(lp_tx_handoff(149, 160, 100, 0x107, gate, driver, &result) == 0x0dcc0001);
    assert(gates == 1 && submitted == 0);
    assert(lp_tx_handoff(150, 150, 100, 0x107, gate, driver, &result) == 0x107);
    assert(gates == 1 && submitted == 0);
    assert(lp_tx_handoff(150, 160, 100, 0x107, gate, driver, &result) == -1);
    assert(gates == 2 && submitted == 1);
    result = 0;
    assert(lp_tx_handoff(149, 160, 100, 0x107, 0, driver, &result) == 0);
    assert(gates == 2 && submitted == 2);
}

int main(void) {
    check_handoff();
    lp_tx_observation_t slot;
    uint8_t frame[24] = {8};
    frame[4] = frame[10] = 2;
    frame[9] = 42;
    frame[15] = 43;
    frame[22] = 16;
    lp_tx_arm(&slot, frame, 100, false);
    assert(lp_tx_poll(&slot, 110, true) == 1);
    lp_tx_arm(&slot, frame, 120, true);
    assert(lp_tx_poll(&slot, 125, false) == 0);
    lp_tx_arm(&slot, frame, 200, true);
    assert(lp_tx_poll(&slot, 201, true) == 0);
    lp_tx_observe(&slot, frame, frame + 10, frame + 4, 204, 2);
    frame[22] = 32;
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 205, 2);
    assert(lp_tx_poll(&slot, 300, true) == 0);
    frame[22] = 16;
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 30201, 2);
    assert(lp_tx_poll(&slot, 30202, true) == 1);
    lp_tx_arm(&slot, frame, 40000, true);
    frame[2] = 9;
    frame[1] = 8;
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 47000, 2);
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 48000, 3);
    assert(lp_tx_poll(&slot, 49000, true) == 0x0702);
    lp_tx_arm(&slot, frame, 50000, true);
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 53000, 3);
    assert(lp_tx_poll(&slot, 55000, true) == 0x0303);
    lp_tx_arm(&slot, frame, 60000, true);
    lp_tx_observe(&slot, frame, frame + 4, frame + 10, 61000, 4);
    assert(lp_tx_poll(&slot, 62000, true) == 1);
}
"""


class TxObservationTest(unittest.TestCase):
    def test_completion_and_timeout(self):
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "check"
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "main",
                 "-x", "c", "-", "-o", exe], input=RUNNER, text=True, check=True
            )
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
