"""Helpers for two-board radio tests: Pi receives, laptop transmits."""
import re
import subprocess
import time

from run import pi_cmd, run


def parse_kv(line):
    return {k: v for k, v in re.findall(r"(\w+)=(\S+)", line)}


def burst(n, length, rx_seconds=20, step=None):
    """Pi listens, laptop sends n packets of `length` bytes (at rate `step`, default the
    link's). Returns (txdone, summary) dicts."""
    st = "" if step is None else f" {step}"
    proc = subprocess.Popen(
        pi_cmd(["cmd", f"rtest rx {rx_seconds}{st}", "--until", "SUMMARY",
                "--timeout", str(rx_seconds + 10)]),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(2.0)  # ssh + port open on the Pi
    tx = run("local", ["cmd", f"rtest tx {n} {length}{st}", "--until", "TXDONE", "--timeout", "60"],
             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out, _ = proc.communicate(timeout=rx_seconds + 30)
    txl = [l for l in tx.stdout.splitlines() if l.startswith("TXDONE")]
    rxl = [l for l in out.splitlines() if l.startswith("SUMMARY")]
    assert txl, f"no TXDONE: {tx.stdout}"
    assert rxl, f"no SUMMARY: {out}"
    return parse_kv(txl[-1]), parse_kv(rxl[-1])


def noise(where, samples=2000, step=None):
    """Idle noise reading on the current channel: dict with avg / peak."""
    st = "" if step is None else f" {step}"
    r = run(where, ["cmd", f"rtest noise {samples}{st}", "--until", "NOISE", "--timeout", "20"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    lines = [l for l in r.stdout.splitlines() if l.startswith("NOISE")]
    assert lines, f"no NOISE: {r.stdout}"
    return parse_kv(lines[-1])
