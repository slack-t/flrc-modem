"""On-air channel management. Run: pytest hil/test_channel_hil.py -m hil -s

Starts both boards on 2438 MHz (inside Wi-Fi channel 6, the office router; the grid has no 2437) and expects the
link to settle on a clean channel by itself within 30 s.
"""
import pathlib
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from test_link_hil import stats, tput  # noqa: E402
from run import run  # noqa: E402

pytestmark = pytest.mark.hil


def set_rdv(mhz):
    for where in ("local", "pi"):
        run(where, ["rdv", str(mhz)], stdout=subprocess.DEVNULL)


def test_starts_on_2438_moves_off():
    try:
        set_rdv(2438)
        t0 = time.time()
        settled = None
        while time.time() - t0 < 30:
            time.sleep(2)
            lo, pi = stats("local"), stats("pi")
            print(f"\n{time.time() - t0:4.0f}s laptop {lo['role']} {lo['link']} chan={lo['chan']} "
                  f"loss_pm={lo['chan_loss_pm']} | pi {pi['role']} {pi['link']} chan={pi['chan']}")
            if (lo["link"] == pi["link"] == "UP" and lo["chan"] == pi["chan"] != "2438"):
                settled = int(lo["chan"])
                break
        assert settled, "link did not leave 2438 within 30 s"
        print(f"settled on {settled} MHz after {time.time() - t0:.0f} s")
        # Loss on the new channel, measured under load.
        tx, rx = tput(["--rx"], ["--tx", "--size", "500"], 15)
        pi = stats("pi")
        lost = int(pi["peer_lost_pkts"])
        got = int(pi["data_rx"]) + int(pi["ctrl_rx"])
        loss = lost / max(1, lost + got)
        print(f"rx goodput {rx['goodput_kbps']} kbps, packet loss {loss:.2%}, "
              f"chan now {pi['chan']}, switches {pi['chan_switch']}")
        assert int(rx["gaps"]) == 0 and int(rx["bad"]) == 0
        assert loss < 0.02
    finally:
        set_rdv(2460)
