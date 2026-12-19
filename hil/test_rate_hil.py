"""Adaptive rate on air. Run: pytest hil/test_rate_hil.py -m hil -s

The Pi receives, the laptop sends. `rate` commands go to whichever board is master.
"""
import pathlib
import re
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from radio import parse_kv  # noqa: E402
from run import pi_cmd, run  # noqa: E402

pytestmark = pytest.mark.hil


def stats(where):
    r = run(where, ["stats"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return parse_kv(r.stdout)


def master():
    for where in ("local", "pi"):
        if stats(where).get("role") == "master":
            return where
    pytest.fail("no board reports role=master")


def wait_step(step, timeout=30):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if all(stats(w).get("rate_step") == str(step) for w in ("local", "pi")):
            return True
        time.sleep(1)
    return False


# Link counters (abandoned, ...) survive reset_stats: compare growth since the run began.
_base = {}


def tput(seconds, pi_extra=(), local_extra=()):
    """One-way transfer laptop -> Pi with STAT lines every 5 s on both ends.
    Returns (tx summary, rx summary, pi STAT lines, laptop STAT lines)."""
    for where in ("local", "pi"):
        run(where, ["cmd", "reset_stats"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        _base[where] = stats(where)
    pi = subprocess.Popen(pi_cmd(["tput", "--seconds", str(seconds + 8), "--rx", "--stats-every", "5",
                                  *pi_extra]),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(3)
    lo = run("local", ["tput", "--seconds", str(seconds), "--tx", "--size", "500", "--stats-every", "5",
                       *local_extra],
             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=seconds + 120)
    out, _ = pi.communicate(timeout=seconds + 120)

    def parts(text, who):
        lines = text.splitlines()
        t = [l for l in lines if l.startswith("TPUT")]
        assert t, f"no TPUT from {who}:\n{text}"
        return parse_kv(t[-1]), [parse_kv(l) for l in lines if l.startswith("STAT ")]
    tx, lo_stats = parts(lo.stdout, "laptop")
    rx, pi_stats = parts(out, "pi")
    print("\nTX", tx, "\nRX", rx)
    for s in pi_stats:
        print(f"  pi t={s.get('t')} step={s.get('rate_step')} margin={s.get('margin_db')} "
              f"rssi={s.get('rssi')} chan={s.get('chan_mhz')}")
    return tx, rx, pi_stats, lo_stats


def at_cmd_args(where_cmds, who):
    return [a for t, line in where_cmds.get(who, []) for a in ("--at-cmd", f"{t}:{line}")]


def no_loss(tx, rx):
    assert int(rx["gaps"]) == 0 and int(rx["bad"]) == 0
    for where in ("local", "pi"):
        assert int(stats(where)["abandoned"]) - int(_base[where]["abandoned"]) == 0


def test_full_margin_runs_step0_600kbps():
    run("local", ["rate", "auto"], stdout=subprocess.DEVNULL)
    run("pi", ["rate", "auto"], stdout=subprocess.DEVNULL)
    assert wait_step(0, 30), "link did not reach step 0"
    tx, rx, _, _ = tput(60)
    no_loss(tx, rx)
    # Over the sender's 60 s (the receiver runs 8 s longer).
    assert int(rx["rx_bytes"]) * 8 / 60 / 1000 >= 600
    assert all(stats(w)["rate_step"] == "0" for w in ("local", "pi"))


def test_forced_rate_mid_transfer_no_loss():
    m = master()
    cmds = {m: [(10, "rate 3"), (20, "rate 1"), (30, "rate auto")]}
    tx, rx, pi_stats, lo_stats = tput(45, at_cmd_args(cmds, "pi"), at_cmd_args(cmds, "local"))
    no_loss(tx, rx)
    steps = {s.get("rate_step") for s in pi_stats}
    assert "3" in steps and "1" in steps, steps
    assert int(rx["rx_sdus"]) == int(tx["tx_sdus"])


def fade_db():
    """RSSI offset that puts the Pi's signal ~1 dB below step 0's sensitivity (-100 dBm),
    whatever the bench's signal is today."""
    rssi = int(stats("pi")["rssi"])
    return max(0, min(60, rssi + 100 + 1))


def test_rssi_offset_steps_down_no_loss():
    assert wait_step(0, 120)
    fade = fade_db()
    try:
        tx, rx, pi_stats, _ = tput(30, ("--at-cmd", f"10:rtest rssi_offset {fade}"))
        no_loss(tx, rx)
        late = [s for s in pi_stats if int(s.get("t", 0)) >= 15]
        assert late and all(int(s["rate_step"]) >= 1 for s in late), [s.get("rate_step") for s in late]
        assert int(stats(master())["rate_down"]) >= 1
    finally:
        run("pi", ["cmd", "rtest rssi_offset 0"], stdout=subprocess.DEVNULL)


def test_rssi_offset_removed_climbs_back():
    # A step lost within 10 min of climbing waits until the fade has left the margin
    # history (21 buckets of 30 s = 10.5 min, plus bucket alignment and 10 s clean), so
    # the climb back can take up to ~11.5 min; bench 2026-12-19: 11.3 min.
    try:
        tx, rx, pi_stats, _ = tput(30, ("--at-cmd", f"5:rtest rssi_offset {fade_db()}",
                                        "--at-cmd", "25:rtest rssi_offset 0"))
        no_loss(tx, rx)
    finally:
        run("pi", ["cmd", "rtest rssi_offset 0"], stdout=subprocess.DEVNULL)
    assert wait_step(0, 900), "no climb back to step 0 within 15 min"
