"""flrcctl: command-line control for the FLRC modem."""
import argparse
import sys
import time

from .device import Device


def main(argv=None):
    ap = argparse.ArgumentParser(prog="flrcctl")
    ap.add_argument("--port", default="/dev/ttyACM0")
    sub = ap.add_subparsers(dest="action", required=True)
    sub.add_parser("hello")
    sub.add_parser("stats")
    c = sub.add_parser("cmd", help="send a raw command and print replies")
    c.add_argument("line")
    c.add_argument("--until", help="keep printing replies until one starts with this")
    c.add_argument("--timeout", type=float, default=2.0)
    a = ap.parse_args(argv)

    with Device(a.port) as dev:
        if a.action == "hello":
            print(" ".join(f"{k}={v}" for k, v in dev.hello().items()))
        elif a.action == "stats":
            print(" ".join(f"{k}={v}" for k, v in dev.stats().items()))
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


if __name__ == "__main__":
    sys.exit(main())
