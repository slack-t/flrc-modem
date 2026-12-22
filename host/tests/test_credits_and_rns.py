import pathlib
import threading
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


def test_late_hello_answer_does_not_overrun(monkeypatch):
    """Bench 2026-12-18: a slow HELLO made the host ask twice; the second, stale answer
    reset the credit count after the first one's credits were spent, and the device
    dropped the extra SDUs (ingress_overrun)."""
    m = FakeModem(free=0, model_buffers=True, hello_delay=0.7)
    monkeypatch.setattr(device_mod.serial, "Serial", lambda: m)
    m.hello_delay = 0.0
    with Device("fake") as dev:
        m.hello_delay = 0.7
        threading.Timer(0.2, lambda: setattr(m, "free", 2)).start()   # freed; CREDIT lost
        for i in range(4):
            try:
                dev.send_sdu(bytes([i + 1]), timeout=3.5)
            except TimeoutError:
                break
        time.sleep(1.0)
    assert m.overrun == 0
    assert len(m.data) == 2


def test_hello_answer_after_the_call_is_ignored(fake):
    """Bench 2026-12-18 (ingress_overrun=1 after the token fix): a second answer to a
    finished hello call arrived after later CREDIT grants were spent and reset the
    count to a stale value."""
    from flrc import hostlink as hl
    with Device("fake") as dev:
        dev.hello()                                    # answered: the call is over
        tok = fake.last_hello_tok
        before = dev.credits
        dev._dispatch(hl.HELLO, f"fw=fake credits=9 tok={tok}".encode())   # a late duplicate
        assert dev.credits == before


def test_hello_concurrent_with_sends_does_not_overrun(monkeypatch):
    """Review 2026-12-18: the Reticulum interface calls hello() while its sender thread
    may be sending; DATA sent while the answer is on its way makes its count stale."""
    m = FakeModem(free=2, model_buffers=True)
    monkeypatch.setattr(device_mod.serial, "Serial", lambda: m)
    with Device("fake") as dev:
        m.hello_delay = 0.5
        t = threading.Thread(target=dev.hello)
        t.start()
        time.sleep(0.1)                                   # hello is in flight
        sent = 0
        for i in range(4):
            try:
                dev.send_sdu(bytes([i + 1]), timeout=1.5)
                sent += 1
            except TimeoutError:
                break
        t.join()
        time.sleep(0.8)
    assert m.overrun == 0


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


def wait_for(cond, s=5.0):
    t0 = time.time()
    while time.time() - t0 < s:
        if cond():
            return True
        time.sleep(0.02)
    return False


def test_rns_counts_and_logs_each_packet(fake, monkeypatch):
    """Diagnostics for a lost Reticulum packet: per-direction packet counters, and one
    log line per packet with a digest, so the same packet can be found in the
    sender's and the receiver's rnsd logs."""
    cls = load_interface(monkeypatch)
    import RNS
    logged = []
    monkeypatch.setattr(RNS, "log", lambda msg, level=3, *a, **k: logged.append(msg))
    owner = Owner()
    iface = cls(owner, {"name": "FLRC test", "port": "fake"})
    try:
        assert wait_for(lambda: iface.online)
        fake.grant(2)
        iface.process_outgoing(b"link request")
        assert wait_for(lambda: len(fake.data) == 1)
        fake.deliver(b"proof")
        assert wait_for(lambda: owner.inbound_pkts == [b"proof"])
        c = iface.counters()
        assert c["queued_pkts"] == 1 and c["tx_pkts"] == 1 and c["rx_pkts"] == 1
        assert c["out_dropped"] == 0 and c["out_queue"] == 0
        import hashlib
        tx_id = hashlib.sha256(b"link request").hexdigest()[:12]
        rx_id = hashlib.sha256(b"proof").hexdigest()[:12]
        assert any(f"pkt tx 12 B {tx_id}" in m for m in logged), logged
        assert any(f"pkt rx 5 B {rx_id}" in m for m in logged), logged
    finally:
        iface.detach()


def test_bitrate_follows_rate_kbps(fake, monkeypatch):
    """Reticulum's bitrate tracks the link's current rate step: 64 % of the coded
    rate (620 of 975 kbps measured at step 0)."""
    cls = load_interface(monkeypatch)
    monkeypatch.setattr(cls, "STATS_POLL_S", 0.1)
    fake.stats_text = "link_up=1 rate_kbps=244"
    iface = cls(Owner(), {"name": "FLRC test", "port": "fake"})
    try:
        assert wait_for(lambda: iface.bitrate == 156160), iface.bitrate
        fake.stats_text = "link_up=1 rate_kbps=975"
        assert wait_for(lambda: iface.bitrate == 624000), iface.bitrate
    finally:
        iface.detach()


def test_interface_loads_flrc_from_its_interfaces_dir(tmp_path):
    """Packaged Reticulum apps (MeshChatX, Sideband) ignore PYTHONPATH: copying the
    `flrc` folder next to the interface file in <configdir>/interfaces must be enough."""
    import shutil
    import subprocess
    import sys
    pytest.importorskip("RNS")
    host = pathlib.Path(__file__).resolve().parents[1]
    ifdir = tmp_path / "interfaces"
    ifdir.mkdir()
    shutil.copy(host / "rns" / "FLRCModemInterface.py", ifdir)
    shutil.copytree(host / "flrc", ifdir / "flrc", ignore=shutil.ignore_patterns("__pycache__"))
    code = (
        "import sys, RNS\n"
        "from RNS.Interfaces.Interface import Interface\n"
        f"RNS.Reticulum.interfacepath = {str(ifdir)!r}\n"
        f"src = open({str(ifdir / 'FLRCModemInterface.py')!r}).read()\n"
        "g = {'Interface': Interface, 'RNS': RNS, '__name__': 'FLRCModemInterface'}\n"
        "exec(compile(src, 'FLRCModemInterface.py', 'exec'), g)\n"
        "assert g['interface_class'].__name__ == 'FLRCModemInterface'\n"
        "import flrc; assert flrc.__file__.startswith(RNS.Reticulum.interfacepath), flrc.__file__\n"
    )
    r = subprocess.run([sys.executable, "-c", code], cwd=tmp_path, capture_output=True,
                       text=True, env={"PATH": "/usr/bin:/bin"})
    assert r.returncode == 0, r.stderr
