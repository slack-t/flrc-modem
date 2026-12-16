"""Raw throughput test over the modem, bypassing Reticulum.

Each SDU is: magic 'TP' | seq u32 LE | len u16 LE | payload derived from seq.
The receiver checks every byte, counts gaps in seq and reports goodput.
"""
import struct
import threading
import time

from .device import DeviceError

MAGIC = b"TP"
_TABLE = bytes(range(256)) * 10


def make_sdu(seq: int, size: int) -> bytes:
    n = size - 8
    off = (seq * 7) % 251
    return MAGIC + struct.pack("<IH", seq, size) + _TABLE[off:off + n]


def check_sdu(d: bytes):
    """Returns seq if the SDU is intact, else None."""
    if len(d) < 8 or d[:2] != MAGIC:
        return None
    seq, size = struct.unpack("<IH", d[2:8])
    if size != len(d) or d != make_sdu(seq, size):
        return None
    return seq


class Receiver:
    def __init__(self):
        self.sdus = self.bytes = self.bad = self.gaps = 0
        self.last = None
        self.t_first = self.t_last = None
        self.after_reboot = 0
        self.dups = 0
        self.rebooted = False

    def take(self, d: bytes):
        now = time.time()
        seq = check_sdu(d)
        if seq is None:
            self.bad += 1
            return
        if self.last is not None:
            if seq > self.last + 1 and not self.rebooted:
                self.gaps += seq - self.last - 1
            if seq <= self.last:
                if self.rebooted:      # a restarted peer re-sends what it had not seen acked
                    self.dups += 1
                else:
                    self.bad += 1      # out of order or duplicate
                return
        self.last = seq
        self.sdus += 1
        self.bytes += len(d)
        if self.rebooted:
            self.after_reboot += 1
        self.t_first = self.t_first or now
        self.t_last = now

    def kbps(self):
        if not self.t_first or self.t_last == self.t_first:
            return 0.0
        return self.bytes * 8 / (self.t_last - self.t_first) / 1000


def run(dev, seconds, tx=False, rx=False, size=500, stall_at=None, stall_for=0, reboot_at=None,
        stats_every=None, rate_kbps=None, at_cmds=()):
    """at_cmds: (seconds, command line) pairs sent to this board during the run; after
    the first one the receiver tolerates gaps and duplicates like after a reboot."""
    at_cmds = sorted(at_cmds)
    stop = time.time() + seconds
    t0 = time.time()
    sent = [0, 0]
    rcv = Receiver()
    done = threading.Event()

    def tx_loop():
        seq = 0
        while time.time() < stop:
            if rate_kbps:                                  # pace to the requested rate
                due = t0 + sent[1] * 8 / (rate_kbps * 1000)
                if due > time.time():
                    time.sleep(min(0.05, due - time.time()))
                    continue
            try:
                dev.send_sdu(make_sdu(seq, size), timeout=1.0)
            except TimeoutError:
                continue
            except (DeviceError, OSError):
                time.sleep(0.2)
                continue
            seq += 1
            sent[0] += 1
            sent[1] += size
        done.set()

    th = threading.Thread(target=tx_loop, daemon=True) if tx else None
    if th:
        th.start()
    stalled = rebooted = False
    next_stats = t0 + stats_every if stats_every else None
    while time.time() < stop:
        el = time.time() - t0
        if next_stats and time.time() >= next_stats:
            next_stats += stats_every
            try:
                st = dev.stats(timeout=1.0)
                st = " ".join(f"{k}={v}" for k, v in st.items())
            except (TimeoutError, DeviceError) as e:
                st = f"stats_error={e!r}"
            print(f"STAT t={el:.0f} sent={sent[0]} rcvd={rcv.sdus} credits={dev.credits} {st}",
                  flush=True)
        if stall_at is not None and not stalled and el >= stall_at:
            dev.pause_reading(True)
            time.sleep(stall_for)
            dev.pause_reading(False)
            stalled = True
        if reboot_at is not None and not rebooted and el >= reboot_at:
            try:
                dev.command("reboot", timeout=1.0)
            except (TimeoutError, DeviceError):
                pass
            time.sleep(1.0)
            dev.reopen()
            rcv.rebooted = rebooted = True
        while at_cmds and el >= at_cmds[0][0]:
            _, line = at_cmds.pop(0)
            try:
                print(f"CMD t={el:.0f} {line}: {dev.command(line, timeout=2.0)}", flush=True)
            except (TimeoutError, DeviceError) as e:
                print(f"CMD t={el:.0f} {line}: error {e!r}", flush=True)
            rcv.rebooted = True
            rcv.after_reboot = 0
        if rx:
            d = dev.recv_sdu(timeout=0.2)
            if d is not None:
                rcv.take(d)
        else:
            time.sleep(0.2)
    if rx:  # drain what is still arriving
        while (d := dev.recv_sdu(timeout=2.0)) is not None:
            rcv.take(d)
    if th:
        th.join(5)
    dt = time.time() - t0
    return {
        "tx_sdus": sent[0], "tx_bytes": sent[1],
        "tx_kbps": round(sent[1] * 8 / dt / 1000, 1),
        "rx_sdus": rcv.sdus, "rx_bytes": rcv.bytes, "goodput_kbps": round(rcv.kbps(), 1),
        # Over the whole requested duration: a stall cannot hide in this one.
        "rx_avg_kbps": round(rcv.bytes * 8 / seconds / 1000, 1),
        "gaps": rcv.gaps, "bad": rcv.bad, "last_seq": rcv.last if rcv.last is not None else -1,
        "rx_after_reboot": rcv.after_reboot, "dups": rcv.dups, "seconds": round(dt, 1),
    }
