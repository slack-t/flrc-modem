"""HostLink transport on the laptop board (loopback mode). Run: pytest hil/test_hostlink_hil.py -m hil"""
import random
import threading
import time

import pytest

from flrc import hostlink as hl
from flrc.device import Device

pytestmark = pytest.mark.hil


def flood(dev, sdus, received, done):
    def rx():
        while len(received) < len(sdus):
            d = dev.recv_sdu(timeout=10)
            if d is None:
                break
            received.append(d)
        done.set()
    t = threading.Thread(target=rx, daemon=True)
    t.start()
    for s in sdus:
        dev.send_sdu(s, timeout=10)
    done.wait(60)


def test_loop_flood_10000(port):
    rng = random.Random(1)
    sdus = [rng.randbytes(rng.randint(1, 2048)) for _ in range(10000)]
    with Device(port) as dev:
        dev.command("reset_stats")
        assert dev.command("loop 1").startswith("OK")
        received, done = [], threading.Event()
        t0 = time.time()
        flood(dev, sdus, received, done)
        dt = time.time() - t0
        st = dev.stats()
        dev.command("loop 0")
    assert len(received) == len(sdus)
    assert received == sdus
    assert st["hl_bad"] == 0
    assert st["ingress_overrun"] == 0
    print(f"loopback {sum(map(len, sdus)) * 8 / dt / 1000:.0f} kbps each way")


def test_reconnect_mid_flood(port):
    rng = random.Random(2)
    first = [rng.randbytes(rng.randint(1, 2048)) for _ in range(500)]
    second = [rng.randbytes(rng.randint(1, 2048)) for _ in range(500)]
    dev = Device(port)
    dev.open()
    dev.command("loop 1")
    for s in first:
        dev.send_sdu(s, timeout=10)
    dev.close()           # do not drain: the device still holds some SDUs
    time.sleep(0.5)
    dev.open()
    try:
        info = dev.hello()
        assert 0 <= int(info["credits"]) <= 32
        # Leftovers from before the reconnect are only SDUs we actually sent. This does
        # NOT show that nothing was lost: what the device wrote while the port was
        # closed is discarded by Linux, with no counter (see host/README.md, Limits).
        # The second batch, sent after the reconnect, must arrive exactly.
        received, done = [], threading.Event()
        stale = []
        while (d := dev.recv_sdu(timeout=0.5)) is not None:
            stale.append(d)
        assert stale == first[len(first) - len(stale):] or all(s in first for s in stale)
        flood(dev, second, received, done)
        assert received == second
        st = dev.stats()
        assert st["hl_bad"] <= 1      # at most the frame cut by the reconnect
        assert st["ingress_overrun"] == 0
    finally:
        dev.command("loop 0")
        dev.close()


def test_zero_length_rejected(port):
    with Device(port) as dev:
        dev.command("reset_stats")
        dev.write_raw(hl.encode(hl.DATA, 0, b""))
        time.sleep(0.2)
        st = dev.stats()
        assert st["sdu_rejected_len"] == 1
        assert int(dev.hello()["credits"]) == 32
