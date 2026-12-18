"""Raw radio bursts between the two boards. Run: pytest hil/test_radio_hil.py -m hil -s"""
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from radio import burst, noise  # noqa: E402

pytestmark = pytest.mark.hil
N = 3000
results = {}


def loss(summary):
    return 1.0 - int(summary["ok"]) / N


# Data-packet airtimes in phy_step.cpp; the measured period must stay under them.
DATA_US = {0: 1360, 1: 2633, 2: 3238, 3: 5054}


@pytest.mark.parametrize("step", [0, 1, 2, 3])
def test_burst_cr34(step):
    tx, rx = burst(N, 127, rx_seconds=30, step=step)
    tx41, rx41 = burst(N, 41, rx_seconds=30, step=step)
    nz = {where: noise(where, step=step) for where in ("local", "pi")}
    print(f"\nSTEP {step} period_us 127B={tx['period_us']} 41B={tx41['period_us']} "
          f"noise local={nz['local']['avg']}/{nz['local']['peak']} pi={nz['pi']['avg']}/{nz['pi']['peak']}")
    if step == 0:
        results["long"] = rx
    assert int(rx["bad"]) == 0          # `foreign` (the sender's link restarting) is not counted
    # Slower steps stay on air up to 3.5x longer per packet, so Wi-Fi hits more of them.
    assert int(rx["ok"]) >= (0.99 if step == 0 else 0.97) * N
    assert float(tx["period_us"]) <= DATA_US[step]


def test_short_packets():
    tx, rx = burst(N, 41)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    long_loss = loss(results["long"]) if "long" in results else 0.01
    assert loss(rx) <= long_loss + 0.01
