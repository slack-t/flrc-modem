"""Reticulum over the FLRC link. Run: pytest hil/test_rns_hil.py -m hil -s

Each host runs its own rnsd with a private config dir (only the FLRC interface,
private instance name), the Pi listens with rncp, the laptop sends a 10 MB random
file. Needs rns==1.6.2 in the laptop .venv and in ~/flrc-bench/.venv on the Pi, and
host/ deployed to ~/flrc-modem on the Pi (hil/deploy_pi.sh).
"""
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from run import PI, PI_PORT, PORT, run  # noqa: E402

pytestmark = pytest.mark.hil

ROOT = pathlib.Path(__file__).resolve().parents[1]
VENV_BIN = ROOT / ".venv" / "bin"
PI_BIN = "~/flrc-bench/.venv/bin"
SIZE = 10 * 1024 * 1024
ANNOUNCE_WAIT_S = 900


def config_text(port, instance):
    return f"""[reticulum]
  enable_transport = No
  share_instance = Yes
  instance_name = {instance}
  panic_on_interface_error = No

[logging]
  loglevel = 7

[interfaces]
  [[FLRC Modem]]
    type = FLRCModemInterface
    enabled = yes
    port = {port}
"""


def ssh(cmd, **kw):
    return subprocess.run(["ssh", PI, cmd], text=True, capture_output=True, **kw)


def prepare_local(tmp):
    cfg = tmp / "rns-config"
    (cfg / "interfaces").mkdir(parents=True)
    (cfg / "config").write_text(config_text(PORT, "flrcbench_lap"))
    shutil.copy(ROOT / "host" / "rns" / "FLRCModemInterface.py", cfg / "interfaces")
    return cfg


def prepare_pi():
    cfg = "~/flrc-modem/rns-config"
    text = config_text(PI_PORT, "flrcbench_pi")
    r = ssh(f"rm -rf {cfg} ~/flrc-modem/rx && mkdir -p {cfg}/interfaces ~/flrc-modem/rx && "
            f"cp ~/flrc-modem/host/rns/FLRCModemInterface.py {cfg}/interfaces/ && "
            f"cat > {cfg}/config", input=text)
    assert r.returncode == 0, r.stderr
    return cfg


def board_stats(tag):
    """Prints both boards' STATS (taken while no rnsd holds the port)."""
    for side in ("local", "pi"):
        r = run(side, ["stats"], capture_output=True, text=True, timeout=30)
        print(f"STATS {tag} {side}: {(r.stdout + r.stderr).strip()}")


def pkt_summary(name, log_text):
    """Interface packet counts from an rnsd log (one 'pkt tx|rx' line per packet)."""
    tx = len(re.findall(r" pkt tx \d+ B ", log_text))
    rx = len(re.findall(r" pkt rx \d+ B ", log_text))
    drops = re.findall(r"packets dropped so far|packet dropped|send failed", log_text)
    print(f"{name} interface: tx_pkts={tx} rx_pkts={rx} drop_lines={len(drops)}")


def keep_logs(tmp_path):
    """Copies both rnsd logs to hil/results/ so a failed transfer can be traced packet
    by packet (the same digest appears in the sender's tx and the receiver's rx line)."""
    stamp = time.strftime("%Y%m%d-%H%M%S")
    out = ROOT / "hil" / "results"
    shutil.copy(tmp_path / "rnsd.log", out / f"rns-fail-{stamp}-laptop.log")
    for name, suffix in (("rnsd.log", "pi"), ("rncp_rx.log", "pi-rncp")):
        # The Pi has no sftp-server, which scp needs: copy over plain ssh.
        (out / f"rns-fail-{stamp}-{suffix}.log").write_text(ssh(f"cat ~/flrc-modem/{name}").stdout)
    print(f"rnsd logs kept as hil/results/rns-fail-{stamp}-*.log")


def rncp_transfer(tmp_path, size):
    """Sends `size` random bytes laptop -> Pi with rncp; returns (hash_ok, kB/s)."""
    payload = os.urandom(size)
    src = tmp_path / "blob.bin"
    src.write_bytes(payload)
    want = hashlib.sha256(payload).hexdigest()

    cfg = prepare_local(tmp_path)
    pcfg = prepare_pi()
    board_stats("before")
    ok = False
    env = dict(os.environ, PYTHONPATH=str(ROOT / "host"), PYTHONUNBUFFERED="1")
    lap_log = open(tmp_path / "rnsd.log", "w")
    lap = subprocess.Popen([str(VENV_BIN / "rnsd"), "--config", str(cfg), "-v"], env=env,
                           stdout=lap_log, stderr=subprocess.STDOUT)
    pi_env = "PYTHONPATH=~/flrc-modem/host PYTHONUNBUFFERED=1"
    try:
        r = ssh(f"cd ~/flrc-modem && (nohup env {pi_env} {PI_BIN}/rnsd --config {pcfg} -v "
                f"> rnsd.log 2>&1 & echo $! > rnsd.pid)")
        assert r.returncode == 0, r.stderr
        time.sleep(8)                                    # both interfaces up, link settled

        ident = f"{pcfg}/rncp_identity"
        r = ssh(f"env {pi_env} {PI_BIN}/rncp --config {pcfg} -i {ident} -p")
        m = re.search(r"Listening on\s*:?\s*<?([0-9a-f]{32})>?", r.stdout + r.stderr)
        assert m, f"no destination hash from rncp -p:\n{r.stdout}{r.stderr}"
        dest = m.group(1)
        listener = subprocess.Popen(
            ["ssh", PI, f"env {pi_env} {PI_BIN}/rncp --config {pcfg} -i {ident} -l -n -b 10 "
                        f"-s ~/flrc-modem/rx -O > ~/flrc-modem/rncp_rx.log 2>&1"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # The listener's first announce waits for its proof-of-work stamp (RNS 1.6),
        # usually 30-120 s on the Pi but with a long tail (over 300 s seen); send only
        # once rnsd has accepted it. "Valid announce" is logged at loglevel 7 only.
        t_wait = time.time()
        accepted = False
        while time.time() - t_wait < ANNOUNCE_WAIT_S:
            # Accepted by the laptop's rnsd, i.e. it crossed the radio link (the Pi's
            # own rnsd also logs it, via its local socket, even with the link down).
            if f"Valid announce for <{dest}>" in (tmp_path / "rnsd.log").read_text():
                accepted = True
                break
            time.sleep(2)
        print(f"listener announce accepted after {time.time() - t_wait:.0f} s")
        assert accepted, (f"the listener's announce did not reach the laptop within "
                          f"{ANNOUNCE_WAIT_S} s (stamp still being computed, or link down)")

        t0 = time.time()
        snd = subprocess.run([str(VENV_BIN / "rncp"), "--config", str(cfg), "-C", "-w", "60",
                              str(src), dest], env=env, capture_output=True, text=True,
                             timeout=900)
        elapsed = time.time() - t0
        text = re.sub(r"[^\x20-\x7e\n]|\x08", "", snd.stdout + snd.stderr)
        print("rncp:", "\n".join(l for l in text.splitlines() if len(l.strip()) > 3)[-1500:])
        assert snd.returncode == 0, "rncp send failed"

        r = ssh("sha256sum ~/flrc-modem/rx/blob.bin")
        got = r.stdout.split()[0] if r.stdout else ""
        rate = size / elapsed / 1000
        print(f"\nrncp {size / 1e6:.0f} MB in {elapsed:.1f} s = {rate:.1f} kB/s, "
              f"hash match {got == want}")
        listener.terminate()
        ok = got == want
        return ok, rate
    finally:
        ssh("cd ~/flrc-modem && kill $(cat rnsd.pid) 2>/dev/null; pkill -f 'rncp --config' ; true")
        lap.terminate()
        lap.wait(10)
        lap_log.close()
        time.sleep(1)                                    # ports released
        board_stats("after")
        pkt_summary("laptop", (tmp_path / "rnsd.log").read_text())
        pkt_summary("pi", ssh("cat ~/flrc-modem/rnsd.log").stdout)
        if not ok:
            keep_logs(tmp_path)
        print("laptop rnsd log tail:\n", (tmp_path / "rnsd.log").read_text()[-3000:])
        print("pi rnsd log tail:\n", ssh("tail -40 ~/flrc-modem/rnsd.log").stdout)


def test_rncp_10mb(tmp_path):
    ok, rate = rncp_transfer(tmp_path, SIZE)
    assert ok
    assert rate >= 45


def test_rncp_1mb(tmp_path):
    ok, _ = rncp_transfer(tmp_path, 1024 * 1024)
    assert ok
