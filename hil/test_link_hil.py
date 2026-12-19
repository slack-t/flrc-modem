"""On-air link acceptance (fixed channel 2460 MHz). Run: pytest hil/test_link_hil.py -m hil -s

Each test starts the receiver on the Pi over ssh, then the sender on the laptop,
and parses the TPUT summary lines both print.
"""
import os
import pathlib
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from radio import parse_kv  # noqa: E402
from run import pi_cmd, run  # noqa: E402

pytestmark = pytest.mark.hil
LONG = int(os.environ.get("FLRC_LONG_SECONDS", "600"))


# Link counters (sdu_crc_fail, abandoned, peer_restart, ...) survive reset_stats, so
# one event would fail every later run until a reboot (baseline 2026-12-19). Checks use
# the growth since the start of the run instead.
_base = {}


def grew(where, key):
    return int(stats(where)[key]) - int(_base[where][key])


def tput(pi_args, local_args, seconds):
    for where in ("local", "pi"):
        run(where, ["cmd", "reset_stats"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        _base[where] = stats(where)
    pi = subprocess.Popen(pi_cmd(["tput", "--seconds", str(seconds + 8), *pi_args]),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(3)
    lo = run("local", ["tput", "--seconds", str(seconds), *local_args],
             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=seconds + 120)
    out, _ = pi.communicate(timeout=seconds + 120)
    def summary(text, who):
        lines = [l for l in text.splitlines() if l.startswith("TPUT")]
        assert lines, f"no TPUT from {who}:\n{text}"
        return parse_kv(lines[-1])
    return summary(lo.stdout, "laptop"), summary(out, "pi")


def stats(where):
    r = run(where, ["stats"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return parse_kv(r.stdout)


def test_goodput_one_way_long():
    tx, rx = tput(["--rx"], ["--tx", "--size", "500"], LONG)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    assert int(rx["gaps"]) == 0
    # Over the whole sending time, not first-to-last SDU: a stall must fail this.
    assert int(rx["rx_bytes"]) * 8 / LONG / 1000 >= 500
    assert int(rx["rx_sdus"]) == int(tx["tx_sdus"])        # everything sent arrived
    for where in ("local", "pi"):
        assert grew(where, "sdu_crc_fail") == 0
        assert grew(where, "abandoned") == 0


def test_bidirectional():
    a, b = tput(["--rx", "--tx", "--size", "500"], ["--rx", "--tx", "--size", "500"], 60)
    print("\nlaptop", a, "\npi", b)
    for s in (a, b):
        assert int(s["bad"]) == 0
        assert int(s["gaps"]) == 0
        assert int(s["rx_bytes"]) * 8 / 60 / 1000 >= 200
    # No exact count here: the Pi starts sending before the laptop's port is open, and
    # Linux discards what arrives on a closed tty (outside the modem's control).


def test_receiver_stall():
    # Link counters survive reset_stats: compare against the value before the run.
    abandoned0 = int(stats("local")["abandoned"])
    tx, rx = tput(["--rx", "--stall-at", "10", "--stall-for", "30"], ["--tx", "--size", "500"], 60)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    assert int(rx["gaps"]) == 0
    assert int(rx["rx_sdus"]) > 1000
    assert int(stats("local")["abandoned"]) == abandoned0


def test_reset_peer_mid_transfer():
    tx, rx = tput(["--rx", "--reboot-at", "15"], ["--tx", "--size", "500"], 45)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    assert int(rx["rx_after_reboot"]) > 1000          # traffic resumed after the reset
    # Queued and in-flight data towards the restarted board is re-sent (dups allowed).
    assert grew("local", "peer_restart") >= 1
    assert grew("local", "sdu_crc_fail") == 0


def test_reconfigure_mid_transfer():
    """Power change (in place) and an rdv change (Link rebuild, new session) on the
    receiving board while data flows: traffic must continue after both."""
    orig = stats("pi")
    try:
        tx, rx = tput(["--rx", "--at-cmd", "10:power 0", "--at-cmd", f"20:rdv {orig['rdv']}"],
                      ["--tx", "--size", "500"], 40)
    finally:
        run("pi", ["power", orig["power"]], stdout=subprocess.DEVNULL)
    print("\nTX", tx, "\nRX", rx)
    assert int(rx["bad"]) == 0
    assert int(rx["rx_after_reboot"]) * 500 * 8 / 15 / 1000 >= 300   # flowing after the rebuild
    assert grew("local", "peer_restart") >= 1
    assert grew("local", "sdu_crc_fail") == 0


def test_radio_reset_mid_transfer_no_loss():
    """The receiving board's SX1280 resets silently while data flows (soak 2026-12-16:
    50 segments abandoned in the outage that followed). Data must be late, not lost."""
    tx, rx = tput(["--rx", "--at-cmd", "10:rtest fault"], ["--tx", "--size", "500"], 30)
    st_lo, st_pi = stats("local"), stats("pi")
    print("\nTX", tx, "\nRX", rx)
    print(f"pi radio_reset={st_pi['radio_reset']} laptop abandoned={st_lo['abandoned']}")
    assert int(st_pi["radio_reset"]) >= 1                     # the fault happened
    assert int(rx["gaps"]) == 0 and int(rx["bad"]) == 0
    assert grew("local", "abandoned") == 0


def test_two_masters_resolve():
    """Both boards forced to master: the higher MAC must step down and data must flow."""
    try:
        for where in ("local", "pi"):
            run(where, ["role", "master"], stdout=subprocess.DEVNULL)
        time.sleep(3)
        st = {w: stats(w) for w in ("local", "pi")}
        print("\n", {w: (s["role"], s["link"]) for w, s in st.items()})
        assert sorted(s["role"] for s in st.values()) == ["master", "slave"]
        assert all(s["link"] == "UP" for s in st.values())
        tx, rx = tput(["--rx"], ["--tx", "--size", "500"], 15)
        assert int(rx["gaps"]) == 0 and int(rx["bad"]) == 0
        assert float(rx["goodput_kbps"]) >= 400
    finally:
        for where in ("local", "pi"):
            run(where, ["role", "auto"], stdout=subprocess.DEVNULL)


def test_radio_silent_reset_recovers():
    """The SX1280 loses its configuration without BUSY sticking (seen on air after
    ~200 s of heavy RX). `rtest fault` resets the chip without reconfiguring it; the
    driver must notice within a few seconds and the link must come back."""
    for _ in range(20):
        if stats("pi")["link"] == "UP":
            break
        time.sleep(0.5)
    before = int(stats("pi")["radio_reset"])
    r = run("pi", ["cmd", "rtest fault"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print("\n", r.stdout.strip())
    up_at = None
    t0 = time.time()
    while time.time() - t0 < 8:
        time.sleep(0.5)
        st = stats("pi")
        if int(st["radio_reset"]) > before and st["link"] == "UP":
            up_at = time.time() - t0
            break
    print(f"link back after {up_at} s" if up_at else "link did not come back")
    assert up_at is not None and up_at < 5
    tx, rx = tput(["--rx"], ["--tx", "--size", "500"], 10)
    assert int(rx["rx_bytes"]) * 8 / 10 / 1000 >= 400
