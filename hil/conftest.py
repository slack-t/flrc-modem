import os
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "host"))


def pytest_configure(config):
    config.addinivalue_line("markers", "hil: needs boards attached")


@pytest.fixture
def port():
    return os.environ.get("FLRC_PORT", "/dev/ttyACM0")
