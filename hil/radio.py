"""Helpers for two-board radio tests: Pi receives, laptop transmits."""
import re
import subprocess
import time

from run import pi_cmd, run


def parse_kv(line):
    return {k: v for k, v in re.findall(r"(\w+)=(\S+)", line)}


def burst(n, length, rx_seconds=20):
    """Pi listens, laptop sends n packets of `length` bytes. Returns (txdone, summary) dicts."""
    proc = subprocess.Popen(
        pi_cmd(["cmd", f"rtest rx {rx_seconds}", "--until", "SUMMARY",
                "--timeout", str(rx_seconds + 10)]),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(2.0)  # ssh + port open on the Pi
    tx = run("local", ["cmd", f"rtest tx {n} {length}", "--until", "TXDONE", "--timeout", "30"],
             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out, _ = proc.communicate(timeout=rx_seconds + 30)
    txl = [l for l in tx.stdout.splitlines() if l.startswith("TXDONE")]
    rxl = [l for l in out.splitlines() if l.startswith("SUMMARY")]
    assert txl, f"no TXDONE: {tx.stdout}"
    assert rxl, f"no SUMMARY: {out}"
    return parse_kv(txl[-1]), parse_kv(rxl[-1])
