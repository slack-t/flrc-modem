#!/usr/bin/env python3
"""THROWAWAY SPIKE host helper: send commands to the burst_test firmware.

Usage:
  bench.py --port /dev/ttyACM0 --cmd "cfg 1300 34 -18 1" --cmd "tx 2000 1" \
           --until TXDONE --timeout 30
  bench.py --port /dev/ttyACM0 --cmd "cfg 1300 34 -18 1" --cmd "rx cont" \
           --listen 20
Prints every line the board sends. With --listen, keeps the session open for
N seconds and sends "ping" at the end so RX prints its final SUMMARY.
"""
import argparse
import sys
import time

import serial


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--cmd", action="append", default=[])
    ap.add_argument("--until", help="stop after a line containing this text")
    ap.add_argument("--timeout", type=float, default=30.0)
    ap.add_argument("--listen", type=float, help="seconds to keep listening")
    args = ap.parse_args()

    s = serial.Serial()
    s.port = args.port
    s.baudrate = 115200
    s.timeout = 0.05
    s.dtr = False  # do not trigger the USB-JTAG auto-reset
    s.rts = False
    s.open()
    time.sleep(0.3)
    s.reset_input_buffer()

    def pump(deadline: float, until: str | None) -> bool:
        buf = b""
        while time.time() < deadline:
            buf += s.read(4096)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode(errors="replace").strip()
                if text:
                    print(text, flush=True)
                if until and until in text:
                    return True
        return False

    found = False
    for c in args.cmd:
        s.write((c + "\n").encode())
        s.flush()
        found = pump(time.time() + 0.3, args.until) or found

    if args.listen:
        pump(time.time() + args.listen, None)
        s.write(b"ping\n")  # ends rx mode -> final SUMMARY
        pump(time.time() + 1.0, None)
        return 0
    if args.until:
        ok = found or pump(time.time() + args.timeout, args.until)
        return 0 if ok else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
