"""Run flrcctl on the laptop board (`local`) or the Pi board (`pi`).

    python hil/run.py local stats
    python hil/run.py pi cmd "rtest rx" --until SUMMARY --timeout 30
"""
import os
import shlex
import subprocess
import sys

PI = os.environ.get("FLRC_PI", "user@pi-host")
PI_PORT = os.environ.get("FLRC_PI_PORT", "/dev/ttyACM0")
PORT = os.environ.get("FLRC_PORT", "/dev/ttyACM0")
HERE = os.path.dirname(os.path.abspath(__file__))


def pi_cmd(args):
    """Shell command that runs flrcctl on the Pi."""
    inner = " ".join(shlex.quote(a) for a in ["--port", PI_PORT, *args])
    return ["ssh", PI, f"cd ~/flrc-modem/host && ~/flrc-bench/.venv/bin/python -m flrc.flrcctl {inner}"]


def local_cmd(args):
    return [sys.executable, "-m", "flrc.flrcctl", "--port", PORT, *args]


def run(where, args, **kw):
    cmd = pi_cmd(args) if where == "pi" else local_cmd(args)
    env = dict(os.environ, PYTHONPATH=os.path.join(HERE, "..", "host"))
    return subprocess.run(cmd, env=env, **kw)


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("local", "pi"):
        sys.exit(__doc__)
    sys.exit(run(sys.argv[1], sys.argv[2:]).returncode)
