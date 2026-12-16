"""Raw radio bursts between the two boards. Run: pytest hil/test_radio_hil.py -m hil -s"""
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from radio import burst  # noqa: E402

pytestmark = pytest.mark.hil
N = 3000
results = {}


def loss(summary):
    return 1.0 - int(summary["ok"]) / N


def test_burst_cr34():
    tx, rx = burst(N, 127)
    print("\nTX", tx, "\nRX", rx)
    results["long"] = rx
    assert float(tx["period_us"]) <= 1400
    assert int(rx["bad"]) == 0
    assert int(rx["ok"]) >= 0.99 * N


def test_short_packets():
    tx, rx = burst(N, 41)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    long_loss = loss(results["long"]) if "long" in results else 0.01
    assert loss(rx) <= long_loss + 0.01
