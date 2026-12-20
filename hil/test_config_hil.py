"""Channel restriction on the boards. Run: pytest hil/test_config_hil.py -m hil -s

Each test sets the boards with `flrcctl config` (nothing saved), runs traffic while
sampling the channel every second on both ends, and restores `chanlist all`, `rdv 2460`.
"""
import pathlib
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from run import pi_cmd, run  # noqa: E402
from test_link_hil import parse_kv, stats  # noqa: E402

pytestmark = pytest.mark.hil


def configure(where, *args):
    r = run(where, ["config", *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(f"\n[{where}] config {' '.join(args)}\n{r.stdout}")
    assert r.returncode == 0, r.stdout


def restore():
    for where in ("local", "pi"):
        run(where, ["config", "--chanlist", "all", "--rdv", "2460"], stdout=subprocess.DEVNULL)


def wait_up(seconds=30):
    t0 = time.time()
    while time.time() - t0 < seconds:
        lo, pi = stats("local"), stats("pi")
        if lo["link"] == pi["link"] == "UP":
            return lo, pi
        time.sleep(1)
    raise AssertionError("link not UP")


def tput_sampled(pi_args, local_args, seconds):
    """Like test_link_hil.tput, with a STATS sample every second on both ends.
    Returns (laptop summary, pi summary, laptop samples, pi samples)."""
    pi = subprocess.Popen(pi_cmd(["tput", "--seconds", str(seconds + 8), "--stats-every", "1", *pi_args]),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(3)
    lo = run("local", ["tput", "--seconds", str(seconds), "--stats-every", "1", *local_args],
             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=seconds + 120)
    out, _ = pi.communicate(timeout=seconds + 120)

    def parse(text, who):
        tp = [l for l in text.splitlines() if l.startswith("TPUT")]
        assert tp, f"no TPUT from {who}:\n{text}"
        samples = [parse_kv(l) for l in text.splitlines() if l.startswith("STAT ") and " chan=" in l]
        assert samples, f"no STAT samples from {who}"
        return parse_kv(tp[-1]), samples

    (lo_sum, lo_s), (pi_sum, pi_s) = parse(lo.stdout, "laptop"), parse(out, "pi")
    return lo_sum, pi_sum, lo_s, pi_s


def chans(samples):
    return sorted({int(s["chan"]) for s in samples})


def test_fixed_channel_holds():
    try:
        for where in ("local", "pi"):
            configure(where, "--chanlist", "2450", "--rdv", "2450")
        wait_up()
        a, b, sa, sb = tput_sampled(["--rx", "--tx", "--size", "500"], ["--rx", "--tx", "--size", "500"], 60)
        print(f"laptop {a}\npi {b}\nchannels laptop {chans(sa)} pi {chans(sb)}")
        assert chans(sa) == [2450] and chans(sb) == [2450]
        for s in (a, b):
            assert int(s["bad"]) == 0 and int(s["gaps"]) == 0
    finally:
        restore()


def test_allowed_list_holds():
    try:
        for where in ("local", "pi"):
            configure(where, "--chanlist", "2440-2460")
        wait_up()
        tx, rx, sa, sb = tput_sampled(["--rx"], ["--tx", "--size", "500"], 120)
        kbps = int(rx["rx_bytes"]) * 8 / 120 / 1000
        print(f"TX {tx}\nRX {rx}\nchannels laptop {chans(sa)} pi {chans(sb)}, one-way {kbps:.0f} kbps")
        assert all(2440 <= c <= 2460 for c in chans(sa) + chans(sb))
        assert int(rx["bad"]) == 0 and int(rx["gaps"]) == 0
        assert int(rx["rx_sdus"]) == int(tx["tx_sdus"])
    finally:
        restore()


def test_mismatch_never_leaves_slave_list():
    try:
        configure("pi", "--chanlist", "2460")              # the laptop keeps `all`
        lo, pi = wait_up()
        print(f"roles: laptop {lo['role']} pi {pi['role']}")
        tx, rx, sa, sb = tput_sampled(["--rx"], ["--tx", "--size", "500"], 60)
        lo, pi = stats("local"), stats("pi")
        master = lo if lo["role"] == "master" else pi
        print(f"RX {rx}\nchannels laptop {chans(sa)} pi {chans(sb)}, master sw_refused={master['sw_refused']}")
        assert chans(sb) == [2460]
        assert chans(sa) == [2460]
        assert lo["link"] == pi["link"] == "UP"
        assert int(rx["bad"]) == 0 and int(rx["gaps"]) == 0
    finally:
        restore()
