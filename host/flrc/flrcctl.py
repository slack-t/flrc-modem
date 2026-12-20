"""flrcctl: command-line control for the FLRC modem."""
import argparse
import sys
import time

from . import config, tput
from .device import Device


def main(argv=None):
    ap = argparse.ArgumentParser(prog="flrcctl")
    ap.add_argument("--port", default="/dev/ttyACM0")
    sub = ap.add_subparsers(dest="action", required=True)
    sub.add_parser("hello")
    sub.add_parser("stats")
    for name, help_ in (("role", "master|slave|auto"), ("mode", "coding rate 12|34|11"),
                        ("power", "output dBm (std -18..13, pa 8..20, unset -18..-6)"), ("rdv", "rendezvous MHz"),
                        ("rate", "auto|0..3 (rate step; acted on by the master)"),
                        ("range", "link length in km, 0..100 (propagation delay)")):
        sub.add_parser(name, help=help_).add_argument("value")
    sub.add_parser("channels", help="per-channel noise score at both ends")
    g = sub.add_parser("config", help="show this board's settings, or change several in a safe order")
    g.add_argument("--board", choices=("std", "pa"))
    g.add_argument("--power", type=int, help="output dBm")
    g.add_argument("--chanlist", help="all | wifi-gaps | MHZ[-MHZ][,...]")
    g.add_argument("--rdv", type=int, help="rendezvous MHz (must be in the chanlist)")
    g.add_argument("--role", choices=("master", "slave", "auto"))
    g.add_argument("--mode", choices=("12", "34", "11"))
    g.add_argument("--rate", help="auto|0..3")
    g.add_argument("--range", type=int, help="km, 0..100")
    g.add_argument("--save", action="store_true", help="store the result in flash")
    sub.add_parser("save", help="store settings in flash")
    sub.add_parser("reboot")
    c = sub.add_parser("cmd", help="send a raw command and print replies")
    c.add_argument("line")
    c.add_argument("--until", help="keep printing replies until one starts with this")
    c.add_argument("--timeout", type=float, default=2.0)
    t = sub.add_parser("tput", help="raw throughput test (run on both ends)")
    t.add_argument("--seconds", type=float, default=30)
    t.add_argument("--size", type=int, default=500)
    t.add_argument("--tx", action="store_true")
    t.add_argument("--rx", action="store_true")
    t.add_argument("--stall-at", type=float)
    t.add_argument("--stall-for", type=float, default=0)
    t.add_argument("--reboot-at", type=float)
    t.add_argument("--stats-every", type=float, help="print device STATS every N seconds")
    t.add_argument("--rate-kbps", type=float, help="limit the sending rate")
    t.add_argument("--at-cmd", action="append", default=[], metavar="SECONDS:COMMAND",
                   help="send a command to this board during the run (repeatable)")
    a = ap.parse_args(argv)

    with Device(a.port) as dev:
        if a.action == "hello":
            print(" ".join(f"{k}={v}" for k, v in dev.hello().items()))
        elif a.action == "stats":
            print(" ".join(f"{k}={v}" for k, v in dev.stats().items()))
        elif a.action == "channels":
            dev.logs.clear()
            r = dev.command("channels", timeout=3.0)
            for line in dev.logs:
                if line.startswith("CHAN "):
                    print(line[5:])
            print(r)
            return 1 if r.startswith("ERR") else 0
        elif a.action in ("role", "mode", "power", "rdv", "rate", "range"):
            r = dev.command(f"{a.action} {a.value}")
            print(r)
            return 1 if r.startswith("ERR") else 0
        elif a.action == "config":
            return run_config(dev, a)
        elif a.action in ("save", "reboot"):
            print(dev.command(a.action))
        elif a.action == "tput":
            if not (a.tx or a.rx):
                ap.error("tput needs --tx and/or --rx")
            if not 8 <= a.size <= 2048:
                ap.error("--size must be 8..2048")
            r = tput.run(dev, a.seconds, tx=a.tx, rx=a.rx, size=a.size, stall_at=a.stall_at, stats_every=a.stats_every, rate_kbps=a.rate_kbps,
                         stall_for=a.stall_for, reboot_at=a.reboot_at,
                         at_cmds=[(float(s.split(":", 1)[0]), s.split(":", 1)[1]) for s in a.at_cmd])
            print("TPUT " + " ".join(f"{k}={v}" for k, v in r.items()), flush=True)
        elif a.action == "cmd":
            line = dev.command(a.line, timeout=a.timeout)
            print(line, flush=True)
            if a.until:
                deadline = time.time() + a.timeout
                while not line.startswith(a.until) and time.time() < deadline:
                    line = dev.next_resp(timeout=max(0.1, deadline - time.time()))
                    if line is None:
                        return 1
                    print(line, flush=True)
            return 0 if not line.startswith("ERR") else 1
    return 0


def run_config(dev, a):
    want = {k: getattr(a, k) for k in ("board", "power", "chanlist", "rdv", "role", "mode", "rate", "range")
            if getattr(a, k) is not None}
    try:
        cur = config.parse_config(dev.command("config"))
        cmds = config.plan_commands(cur, want)
    except ValueError as e:
        print(f"ERR {e}")
        return 1
    if a.save:
        cmds.append("save")
    for line in cmds:
        r = dev.command(line)
        print(f"> {line}: {r}")
        if not r.startswith("OK"):
            failed = True
            break
    else:
        failed = False
    if failed:
        print("stopped; the board is now at:")
    if cmds:
        try:
            cur = config.parse_config(dev.command("config"))
        except ValueError as e:
            print(f"ERR {e}")
            return 1
    width = max(len(k) for k in cur)
    for k, v in cur.items():
        print(f"{k:<{width}}  {v}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
