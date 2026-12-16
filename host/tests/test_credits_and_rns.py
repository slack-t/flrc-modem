import pathlib
import time

import pytest

from flrc import device as device_mod
from flrc.device import Device
from fake_modem import FakeModem


@pytest.fixture
def fake(monkeypatch):
    m = FakeModem(free=2)
    monkeypatch.setattr(device_mod.serial, "Serial", lambda: m)
    return m


def test_send_resyncs_credits_lost_on_usb(fake):
    """The device took both SDUs and freed its buffers, but the CREDIT frames were
    corrupted on USB (hl_bad on the device side, nothing on ours). The host must
    recover its credits instead of starving for good."""
    with Device("fake") as dev:
        dev.send_sdu(b"a", timeout=1)
        dev.send_sdu(b"b", timeout=1)
        assert dev.credits == 0
        dev.send_sdu(b"c", timeout=4)                 # resync via HELLO, no grant
    assert fake.data == [b"a", b"b", b"c"]


def test_no_resync_while_credits_flow(fake):
    with Device("fake") as dev:
        hellos = fake.hellos
        for i in range(20):
            if dev.credits == 0:
                fake.grant(2)
            dev.send_sdu(bytes([i + 1]), timeout=1)
        assert fake.hellos == hellos


class _AnyDefaults:
    """Stands in for the running Reticulum instance the Interface base class asks
    for its ingress-control defaults."""
    def __getattr__(self, name):
        return lambda *a: 0


def load_interface(monkeypatch):
    RNS = pytest.importorskip("RNS")
    monkeypatch.setattr(RNS.Reticulum, "get_instance", staticmethod(lambda: _AnyDefaults()))
    from RNS.Interfaces.Interface import Interface
    src = pathlib.Path(__file__).resolve().parents[1] / "rns" / "FLRCModemInterface.py"
    g = {"Interface": Interface, "RNS": RNS, "__name__": "FLRCModemInterface"}
    exec(compile(src.read_text(), str(src), "exec"), g)
    return g["interface_class"]


class Owner:
    def __init__(self):
        self.inbound_pkts = []

    def inbound(self, data, iface):
        self.inbound_pkts.append(data)


def test_rns_send_never_blocks_transport(fake, monkeypatch):
    """Reticulum calls process_outgoing from Transport: with the radio link down the
    modem grants no credits, and the call must still return at once."""
    fake.free = 0
    cls = load_interface(monkeypatch)
    iface = cls(Owner(), {"name": "FLRC test", "port": "fake"})
    try:
        for _ in range(50):
            if iface.online:
                break
            time.sleep(0.05)
        assert iface.online
        t0 = time.time()
        for _ in range(3):
            iface.process_outgoing(b"x" * 100)
        assert time.time() - t0 < 0.2
        fake.grant(3)                                  # link back: queued packets go out
        for _ in range(100):
            if len(fake.data) == 3:
                break
            time.sleep(0.05)
        assert fake.data == [b"x" * 100] * 3
    finally:
        iface.detach()
