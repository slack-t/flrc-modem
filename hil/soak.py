"""Long soak of the two-board link. Run: python hil/soak.py --hours 12

Every 5-minute cycle:
  * a 50 kbps flood of small SDUs laptop -> Pi for ~4.5 min, both ends logging device
    STATS every 10 s into hil/results/soak-<stamp>.csv;
  * one rncp transfer (1 MB) through rnsd on both hosts (rnsd owns the serial port, so
    it runs between floods, not during them).
Every 2 h the Pi board is rebooted at the start of a cycle (peer reset).

Exits non-zero on: any sdu_crc_fail > 0, the link reported DOWN for > 10 s outside a
planned reboot, a stats query failing, SDU gaps/corruption in a flood, or an rncp failure.
"""
import argparse
import csv
import datetime as dt
import pathlib
import re
import subprocess
import sys
import threading
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from run import pi_cmd, run  # noqa: E402

CYCLE_S = 300
FLOOD_S = 270
REBOOT_EVERY_S = 2 * 3600
STATS_EVERY = 10
FIELDS = ["time", "side", "t", "link", "role", "chan", "rssi", "sent", "rcvd", "sdu_crc_fail",
          "sdu_delivered", "abandoned", "tx_retx", "radio_crc", "radio_reset", "sync_loss",
          "peer_restart", "chan_switch", "chan_fallback", "ingress_overrun", "stats_error"]


def parse_kv(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


class Soak:
    def __init__(self, hours, out):
        self.end = time.time() + hours * 3600
        self.out = out
        self.failures = []
        self.writer = csv.DictWriter(out.open("w", newline=""), FIELDS, extrasaction="ignore")
        self.writer.writeheader()
        self.lock = threading.Lock()
        self.down_since = {}
        self.grace_until = 0.0

    def fail(self, why):
        print(f"FAIL {why}", flush=True)
        self.failures.append(why)

    def stat_line(self, side, line):
        kv = parse_kv(line[5:])
        kv["time"] = dt.datetime.now().isoformat(timespec="seconds")
        kv["side"] = side
        with self.lock:
            self.writer.writerow(kv)
        if "stats_error" in kv:
            self.fail(f"{side}: stats query failed: {kv['stats_error']}")
            return
        if int(kv.get("sdu_crc_fail", 0)) > 0:
            self.fail(f"{side}: sdu_crc_fail={kv['sdu_crc_fail']}")
        now = time.time()
        if kv.get("link") == "DOWN" and now > self.grace_until:
            since = self.down_since.setdefault(side, now)
            if now - since > 10:
                self.fail(f"{side}: link down for {now - since:.0f} s")
        else:
            self.down_since.pop(side, None)

    def pump(self, proc, side, summary):
        for line in proc.stdout:
            if line.startswith("STAT "):
                self.stat_line(side, line)
            elif line.startswith("TPUT "):
                summary[side] = parse_kv(line[5:])

    def flood(self):
        summary = {}
        pi = subprocess.Popen(pi_cmd(["tput", "--rx", "--seconds", str(FLOOD_S + 8),
                                      "--stats-every", str(STATS_EVERY)]),
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        tp = threading.Thread(target=self.pump, args=(pi, "pi", summary), daemon=True)
        tp.start()
        time.sleep(3)
        lo = run("local", ["tput", "--tx", "--size", "100", "--rate-kbps", "50",
                           "--seconds", str(FLOOD_S), "--stats-every", str(STATS_EVERY)],
                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                 timeout=FLOOD_S + 120)
        for line in lo.stdout.splitlines():
            if line.startswith("STAT "):
                self.stat_line("laptop", line)
            elif line.startswith("TPUT "):
                summary["laptop"] = parse_kv(line[5:])
        pi.wait(timeout=FLOOD_S + 120)
        tp.join(5)
        rx, tx = summary.get("pi"), summary.get("laptop")
        if not rx or not tx:
            self.fail(f"flood: missing summary ({list(summary)})")
            return
        if int(rx["gaps"]) or int(rx["bad"]):
            self.fail(f"flood: gaps={rx['gaps']} bad={rx['bad']}")
        print(f"flood: sent {tx['tx_sdus']} rcvd {rx['rx_sdus']} ({rx['rx_avg_kbps']} kbps)",
              flush=True)

    def rncp(self):
        r = subprocess.run([sys.executable, "-m", "pytest", str(HERE / "test_rns_hil.py"), "-m",
                            "hil", "-q", "-s", "-x", "-k", "rncp_1mb"],
                           capture_output=True, text=True, timeout=1500)
        m = re.search(r"rncp .* = ([0-9.]+) kB/s", r.stdout)
        print(f"rncp: {'ok' if r.returncode == 0 else 'FAILED'} "
              f"{m.group(1) + ' kB/s' if m else ''}", flush=True)
        for line in r.stdout.splitlines():               # board STATS and packet counts
            if line.startswith("STATS ") or " interface: tx_pkts=" in line \
                    or line.startswith("listener announce"):
                print("  " + line, flush=True)
        if r.returncode != 0:
            log = HERE / "results" / f"rns-fail-{time.strftime('%Y%m%d-%H%M%S')}-pytest.log"
            log.write_text(r.stdout + r.stderr)
            print(f"  full rncp test output: {log}", flush=True)
            self.fail("rncp transfer failed:\n" + r.stdout[-1500:])

    def reboot_pi(self):
        print("rebooting the Pi board", flush=True)
        run("pi", ["reboot"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.grace_until = time.time() + 30
        time.sleep(5)

    def main(self):
        start = last_reboot = time.time()
        cycle = 0
        while time.time() < self.end and not self.failures:
            cycle += 1
            t0 = time.time()
            print(f"--- cycle {cycle} at {(t0 - start) / 3600:.2f} h", flush=True)
            if t0 - last_reboot >= REBOOT_EVERY_S:
                self.reboot_pi()
                last_reboot = time.time()
            self.flood()
            if self.failures:
                break
            self.rncp()
            rest = CYCLE_S - (time.time() - t0)
            if rest > 0:
                time.sleep(rest)
        print(f"soak done: {cycle} cycles, {len(self.failures)} failures, log {self.out}")
        return 1 if self.failures else 0


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--hours", type=float, default=12)
    a = ap.parse_args()
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M")
    out = HERE / "results" / f"soak-{stamp}.csv"
    out.parent.mkdir(exist_ok=True)
    sys.exit(Soak(a.hours, out).main())
